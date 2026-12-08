// Iron Court - real-time 3D view. See View.h.
//
// World axes (shared with the Sim, audio and physics): x along the stage (right = +), y up,
// z away from the camera (0 = the fight line). OpenGL is right-handed, so everything is drawn
// through a z mirror (render z = -world z); back-face culling is off for that reason.
#include "View.h"
#include "raymath.h"
#include "rlgl.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <chrono>
#include <random>
#include <thread>

// two OpenGL 1.1 entry points rlgl doesn't wrap (clip planes for the dismemberment cut); exported by opengl32.dll
extern "C" __declspec(dllimport) void __stdcall glEnable(unsigned int cap);
extern "C" __declspec(dllimport) void __stdcall glDisable(unsigned int cap);

// OpenGL 1.1 entry point from opengl32.dll (raylib's loader keeps its own pointers private)
extern "C" __declspec(dllimport) void __stdcall glClear(unsigned int mask);

namespace ic {

namespace {
    const char* kLitVS = R"(#version 330
in vec3 vertexPosition; in vec2 vertexTexCoord; in vec3 vertexNormal; in vec4 vertexColor; in vec4 vertexTangent;
uniform mat4 mvp; uniform mat4 matModel; uniform mat4 matNormal; uniform mat4 lightVP;
// floors: 1 = mapped in world space, 2 = also the deformable ground (height + snow layer from the ground simulation)
uniform int groundOn; uniform sampler2D groundTex; uniform vec4 groundRect;
out vec3 fragPos; out vec2 fragUV; out vec3 fragNormal; out vec4 fragColor; out vec4 fragLight; out vec3 fragTangent;
void main() {
    vec3 vp = vertexPosition;
    vec4 wp = matModel * vec4(vp, 1.0);
    if (groundOn == 2) {
        vec2 sz = groundRect.zw - groundRect.xy;
        vec2 g = vec2((wp.x - groundRect.x) / sz.x, (-wp.z - groundRect.y) / sz.y);   // render z is mirrored
        float edge = clamp(min(min(g.x, 1.0 - g.x) * sz.x, min(g.y, 1.0 - g.y) * sz.y) / 0.8, 0.0, 1.0);
        vec4 s = textureLod(groundTex, g, 0.0);
        vp.y += (s.r + s.g) * edge;   // the floor's model matrix has no y scale
        wp = matModel * vec4(vp, 1.0);
    }
    fragPos = wp.xyz; fragUV = groundOn >= 1 ? vec2(wp.x, -wp.z) / 2.2 : vertexTexCoord; fragColor = vertexColor;
    fragNormal = normalize(vec3(matNormal * vec4(vertexNormal, 0.0)));
    fragTangent = normalize(vec3(matModel * vec4(vertexTangent.xyz, 0.0)));
    fragLight = lightVP * wp;
    gl_Position = mvp * vec4(vp, 1.0);
})";

    // immediate-mode batches arrive already in world space
    const char* kBatchVS = R"(#version 330
in vec3 vertexPosition; in vec2 vertexTexCoord; in vec3 vertexNormal; in vec4 vertexColor;
uniform mat4 mvp; uniform mat4 lightVP;
out vec3 fragPos; out vec2 fragUV; out vec3 fragNormal; out vec4 fragColor; out vec4 fragLight; out vec3 fragTangent;
void main() {
    fragPos = vertexPosition; fragUV = vertexTexCoord; fragColor = vertexColor;
    fragNormal = length(vertexNormal) > 0.1 ? normalize(vertexNormal) : vec3(0.0, 1.0, 0.0);
    fragTangent = vec3(1.0, 0.0, 0.0);
    fragLight = lightVP * vec4(vertexPosition, 1.0);
    gl_Position = mvp * vec4(vertexPosition, 1.0);
})";

    // skinned fighters: each vertex follows up to four of the twelve ragdoll bodies (linear blend skinning);
    // parts[i] maps the rest pose to where the physics has that body now (world space, before the z mirror)
    const char* kSkinVS = R"(#version 330
in vec3 vertexPosition; in vec2 vertexTexCoord; in vec3 vertexNormal; in vec4 vertexColor;
layout(location = 8) in vec4 partIds; layout(location = 9) in vec4 partWeights;
uniform mat4 mvp; uniform mat4 matModel; uniform mat4 lightVP; uniform mat4 parts[12];
// dismemberment: cutSide 0 whole body; 1 the body below the cut (the cut part's weights removed); 2 the cut-off part
// above it, rigid on its own bone. The cut is a plane at height cutY in the rest pose (gl_ClipDistance).
uniform int cutSide; uniform int cutPart; uniform float cutY;
out vec3 fragPos; out vec2 fragUV; out vec3 fragNormal; out vec4 fragColor; out vec4 fragLight; out vec3 fragTangent;
void main() {
    mat4 S = parts[int(partIds.x)] * partWeights.x + parts[int(partIds.y)] * partWeights.y
           + parts[int(partIds.z)] * partWeights.z + parts[int(partIds.w)] * partWeights.w;
    gl_ClipDistance[0] = 1.0;
    if (cutSide == 2) { S = parts[cutPart]; gl_ClipDistance[0] = vertexPosition.y - cutY; }
    else if (cutSide == 1) {
        vec4 w = partWeights * vec4(int(partIds.x) != cutPart, int(partIds.y) != cutPart, int(partIds.z) != cutPart, int(partIds.w) != cutPart);
        float sum = w.x + w.y + w.z + w.w;
        S = sum < 0.01 ? parts[2] : (parts[int(partIds.x)] * w.x + parts[int(partIds.y)] * w.y + parts[int(partIds.z)] * w.z + parts[int(partIds.w)] * w.w) / sum;
        gl_ClipDistance[0] = cutY - vertexPosition.y;
    }
    vec4 wp = S * vec4(vertexPosition, 1.0);
    vec4 rp = matModel * wp;
    fragPos = rp.xyz; fragUV = vertexTexCoord; fragColor = vertexColor; fragTangent = vec3(1.0, 0.0, 0.0);
    fragNormal = normalize(mat3(matModel) * (mat3(S) * vertexNormal));
    fragLight = lightVP * rp;
    gl_Position = mvp * wp;
})";

    // the sea: a sum of Gerstner (trochoidal) waves running toward the beach at the deep-water speed
    // c = sqrt(g / k); they shoal as they reach the sloping sand. Normals and the crest folding (for
    // whitecaps) come from finite differences of the displaced surface.
    const char* kOceanVS = R"(#version 330
in vec3 vertexPosition; in vec2 vertexTexCoord; in vec3 vertexNormal; in vec4 vertexColor;
uniform mat4 mvp; uniform mat4 matModel; uniform mat4 lightVP; uniform float time; uniform float seaLevel;
uniform float seaState;   // 1 = a moderate breeze; the weather's wind raises it (storm surf) or lowers it (glassy dawn)
out vec3 fragPos; out vec2 fragUV; out vec3 fragNormal; out vec4 fragColor; out vec4 fragLight; out vec3 fragTangent;
// direction (toward the beach), wavelength (m), amplitude (m): a long swell from a distant storm plus the local wind sea
const vec4 W[10] = vec4[10](vec4(-0.10, -1.00, 31.0, 0.34), vec4(0.35, -0.94, 18.0, 0.20), vec4(-0.50, -0.86, 9.5, 0.10),
                            vec4(0.70, -0.70, 5.3, 0.05), vec4(-0.20, -0.98, 3.1, 0.03), vec4(0.90, -0.40, 2.0, 0.015),
                            vec4(-0.05, -1.00, 52.0, 0.30), vec4(0.15, -0.99, 13.0, 0.12), vec4(-0.35, -0.94, 7.1, 0.07), vec4(0.55, -0.83, 1.3, 0.008));
vec3 Wave(vec2 xz) {
    vec3 p = vec3(xz.x, seaLevel, xz.y);
    float shoal = clamp((xz.y - 14.0) / 30.0, 0.0, 1.0);
    for (int i = 0; i < 10; i++) {
        vec2 dir = normalize(W[i].xy);
        float k = 6.2831853 / W[i].z, c = sqrt(9.81 / k);
        float wind = W[i].z > 25.0 ? mix(1.0, seaState, 0.4) : seaState * (W[i].z < 6.0 ? seaState : 1.0);   // the swell barely cares about the local wind; short waves most
        float A = W[i].w * (0.35 + 0.65 * shoal) * wind;
        float Q = 0.75 / (k * A * 10.0 + 1e-4);
        float f = k * (dot(dir, xz) - c * time);
        p.x += Q * A * dir.x * cos(f); p.z += Q * A * dir.y * cos(f); p.y += A * sin(f);
    }
    p.y += 0.06 * sin(time * 0.75 - xz.y * 0.35) * (1.0 - shoal);   // the swash running up and down the beach
    return p;
}
void main() {
    vec2 xz = vertexPosition.xz;
    float e = 0.2 + length(xz) * 0.002;
    vec3 p = Wave(xz), px = Wave(xz + vec2(e, 0.0)), pz = Wave(xz + vec2(0.0, e));
    vec3 n = normalize(cross(pz - p, px - p)); if (n.y < 0.0) n = -n;
    float J = ((px.x - p.x) / e) * ((pz.z - p.z) / e) - ((px.z - p.z) / e) * ((pz.x - p.x) / e);   // < 1 where crests fold
    vec4 rp = matModel * vec4(p, 1.0);
    fragPos = rp.xyz; fragUV = xz; fragNormal = normalize(mat3(matModel) * n); fragTangent = vec3(1.0, 0.0, 0.0);
    fragColor = vec4(clamp((0.85 - J) * 2.5, 0.0, 1.0), clamp((p.y - seaLevel) / 0.4, 0.0, 1.0), 0.0, 1.0);
    fragLight = lightVP * rp;
    gl_Position = mvp * vec4(p, 1.0);
})";

    // Hybrid ray-traced shading. Every pixel traces rays through the scene's real shapes (the
    // fighters' body parts and the braziers as capsules, the walls as boxes, the floor plane):
    //   shadows   - one ray per light; the penumbra comes from the light's real angular size
    //               (moon 0.5 deg, a 25 cm torch flame at its distance) via the closest approach
    //               of the ray to each occluder (exact for capsules, so no noise and no shadow map)
    //   occlusion - analytic ambient occlusion of each capsule (contact shadows under feet, between arms and body)
    //   reflection- a traced mirror ray, shaded with direct light, for glossy surfaces: water, puddles,
    //               wet stone, fresh blood, iron. Roughness fades it out (Fresnel-weighted).
    const char* kLitFS = R"(#version 330
in vec3 fragPos; in vec2 fragUV; in vec3 fragNormal; in vec4 fragColor; in vec4 fragLight; in vec3 fragTangent;
uniform sampler2D texture0; uniform sampler2D texture2; uniform sampler2D texture3; uniform sampler2D shadowMap;
uniform sampler2D wallTex; uniform sampler2D waterTex;
uniform vec4 colDiffuse; uniform vec3 viewPos; uniform vec3 moonDir; uniform vec3 torchPos[2]; uniform vec3 torchCol[2];
uniform float useMaps; uniform vec2 uvScale; uniform vec2 uvOffset; uniform float roughness; uniform float flash; uniform float sheen; uniform int debugMode;
uniform int rtOn; uniform int capCount;
uniform vec4 capA[40]; uniform vec4 capB[40]; uniform vec4 capCol[40]; uniform vec4 groupBound[3]; uniform int groupEnd[3];
uniform int surfaceMode; uniform float wetness; uniform float porosity; uniform float puddles; uniform float snowCover; uniform float rain; uniform float time;
uniform vec4 waterRect; uniform vec2 waterTexel;
uniform int groundOn; uniform int groundSurf; uniform sampler2D groundTex; uniform vec4 groundRect; uniform vec2 groundTexel;
uniform sampler2D liquidTex;   // the liquid film: r blood (m), g blood soaked into the ground (m), b blood age (s), a dried crust (m)
uniform vec4 mud4; uniform vec4 sand4; uniform vec4 snow4;   // skinned fighters: ground picked up on the skin, per region
uniform float seaState;
// the key light (sun or moon) and the sky that lights everything else, from the lighting preset
uniform vec3 keyColor; uniform float keyTan; uniform vec3 ambTop; uniform vec3 ambBottom;
uniform vec3 fogColor; uniform float fogDensity; uniform vec3 skyZenith; uniform vec3 skyHorizon;
// skinned fighters: clothing colours and damage per body region (head, body, legs, arms)
uniform vec3 clothCol; uniform vec3 wrapCol; uniform vec4 bloodCover4; uniform vec4 bruise4; uniform float pale;
uniform int selfGroup;   // the fighter being drawn (0 / 1), -1 for everything else
uniform int fighterShadowMap;   // 1: the shadow map holds the fighters' real silhouettes
uniform float normalGl;  // 1: glTF (OpenGL) normal maps, 0: DirectX-style
uniform int wallsOn;     // the courtyard's walls exist
uniform mat4 lightVPWide; uniform sampler2D shadowWide;   // second, wide shadow cascade for the scenery
out vec4 finalColor;

const float PI = 3.14159265;
const float WaterDepth = 0.06;
const vec3 WallC[3] = vec3[3](vec3(0.0, 1.2, -7.3), vec3(-7.6, 1.2, -1.75), vec3(7.6, 1.2, -1.75));
const vec3 WallH[3] = vec3[3](vec3(9.3, 1.2, 0.3), vec3(0.3, 1.2, 5.3), vec3(0.3, 1.2, 5.3));
vec3 Ambient(vec3 n) { return mix(ambBottom, ambTop, clamp(n.y * 0.5 + 0.5, 0.0, 1.0)); }   // sky above, ground bounce below
vec3 EnvBRDF(vec3 F0, float rough, float NdV) {   // split-sum environment BRDF (Karis' analytic fit)
    vec4 r = rough * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
    float a004 = min(r.x * r.x, exp2(-9.28 * NdV)) * r.x + r.y;
    vec2 AB = vec2(-1.04, 1.04) * a004 + r.zw;
    return F0 * AB.x + AB.y;
}

float Hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float Noise(vec2 p) {
    vec2 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);
    return mix(mix(Hash(i), Hash(i + vec2(1.0, 0.0)), f.x), mix(Hash(i + vec2(0.0, 1.0)), Hash(i + vec2(1.0, 1.0)), f.x), f.y);
}
float Pcf(sampler2D sm, vec3 p, float bias) {
    vec2 texel = 1.0 / vec2(textureSize(sm, 0));
    float s = 0.0;
    for (int x = -2; x <= 2; x++) for (int y = -2; y <= 2; y++)
        s += (p.z - bias > texture(sm, p.xy + vec2(x, y) * texel * 1.5).r) ? 0.0 : 1.0;
    return s / 25.0;
}
float ShadowMap(vec3 N) {
    // a person's or a rock's sun shadow fades out within ~200 m (the sun is half a degree wide); beyond the
    // stage the maps would only alias, so far scenery is left unshadowed by them
    if (length(viewPos - fragPos) > 120.0) return 1.0;
    vec3 p = fragLight.xyz / fragLight.w * 0.5 + 0.5;
    if (fighterShadowMap == 1) {   // tight cascade around the fighters, then the wide one for the scenery
        if (p.x > 0.02 && p.x < 0.98 && p.y > 0.02 && p.y < 0.98 && p.z <= 1.0) return Pcf(shadowMap, p, 0.00002 + 0.00004 * (1.0 - abs(N.y)));
        vec4 lw = lightVPWide * vec4(fragPos, 1.0);
        vec3 q = lw.xyz / lw.w * 0.5 + 0.5;
        if (q.x < 0.0 || q.x > 1.0 || q.y < 0.0 || q.y > 1.0 || q.z > 1.0) return 1.0;
        return Pcf(shadowWide, q, 0.00004 + 0.0001 * (1.0 - abs(N.y)));
    }
    if (p.x < 0.0 || p.x > 1.0 || p.y < 0.0 || p.y > 1.0 || p.z > 1.0) return 1.0;
    // orthographic depth spans 1000 m: 0.00003 is 3 cm. The tight fighter-only map needs a much finer bias.
    float bias = fighterShadowMap == 1 ? 0.00002 + 0.00004 * (1.0 - abs(N.y)) : 0.0008 + 0.0015 * (1.0 - abs(N.y));
    vec2 texel = 1.0 / vec2(textureSize(shadowMap, 0));
    float s = 0.0;
    for (int x = -2; x <= 2; x++) for (int y = -2; y <= 2; y++)
        s += (p.z - bias > texture(shadowMap, p.xy + vec2(x, y) * texel * 1.5).r) ? 0.0 : 1.0;
    return s / 25.0;
}
vec3 Brdf(vec3 N, vec3 V, vec3 L, vec3 albedo, float rough, float metal) {
    float NdL = max(dot(N, L), 0.0);
    if (NdL <= 0.0) return vec3(0.0);
    vec3 H = normalize(L + V);
    float NdH = max(dot(N, H), 0.0), NdV = max(dot(N, V), 0.001);
    float a = rough * rough, a2 = a * a, dn = NdH * NdH * (a2 - 1.0) + 1.0;
    float D = a2 / (PI * dn * dn);
    float k = (rough + 1.0) * (rough + 1.0) / 8.0;
    float G = NdV / (NdV * (1.0 - k) + k) * NdL / (NdL * (1.0 - k) + k);
    vec3 F0 = mix(vec3(0.04), albedo, metal);
    vec3 F = F0 + (1.0 - F0) * pow(1.0 - max(dot(H, V), 0.0), 5.0);
    vec3 spec = D * G * F / max(4.0 * NdV * NdL, 0.001);
    vec3 kd = (1.0 - F) * (1.0 - metal);
    return (kd * albedo / PI + spec) * NdL;
}

// ---- ray tracing against the scene
vec2 SegSeg(vec3 p, vec3 d1, vec3 q, vec3 d2) {          // closest points of two segments
    vec3 r = p - q;
    float a = dot(d1, d1), e = dot(d2, d2), f = dot(d2, r), c = dot(d1, r), b = dot(d1, d2);
    float den = a * e - b * b;
    float s = den > 1e-9 ? clamp((b * f - c * e) / den, 0.0, 1.0) : 0.0;
    float t = (b * s + f) / e;
    if (t < 0.0) { t = 0.0; s = clamp(-c / a, 0.0, 1.0); }
    else if (t > 1.0) { t = 1.0; s = clamp((b - c) / a, 0.0, 1.0); }
    return vec2(s, t);
}
// visibility of a light of angular radius atan(tanT) in direction L, up to distance maxT
// skip: a group to leave out (the fighter being shaded); fighters: include the fighters at all
float RtShadow(vec3 ro, vec3 L, float maxT, float tanT, int skip, bool fighters) {
    float vis = 1.0; int start = 0;
    vec3 d1 = L * maxT;
    for (int g = 0; g < 3; g++) {
        int end = groupEnd[g];
        vec4 bs = groupBound[g];
        if (bs.w > 0.0 && g != skip && (fighters || g == 2)) {
            float tc = clamp(dot(bs.xyz - ro, L), 0.0, maxT);
            if (length(ro + L * tc - bs.xyz) < bs.w + tc * tanT + 0.05) {
                for (int i = start; i < end; i++) {
                    vec3 a = capA[i].xyz, ba = capB[i].xyz - a;
                    // a point on a body's own skin sits inside or on that part's capsule: it doesn't shadow itself
                    if (length(ro - a - ba * clamp(dot(ro - a, ba) / dot(ba, ba), 0.0, 1.0)) < capA[i].w * 1.3 + 0.03) continue;
                    vec2 st = SegSeg(ro, d1, a, ba);
                    float dist = length(ro + d1 * st.x - a - ba * st.y) - capA[i].w;
                    float t = max(st.x * maxT, 0.002);
                    vis = min(vis, clamp(0.5 + 0.5 * dist / (t * tanT), 0.0, 1.0));
                }
            }
        }
        start = end;
    }
    return vis * vis * (3.0 - 2.0 * vis);
}
float RtAO(vec3 p, vec3 n) {
    float ao = 1.0; int start = 0;
    for (int g = 0; g < 3; g++) {
        int end = groupEnd[g];
        vec4 bs = groupBound[g];
        if (bs.w > 0.0 && g != selfGroup && length(p - bs.xyz) < bs.w + 0.5) {
            for (int i = start; i < end; i++) {
                vec3 a = capA[i].xyz, ba = capB[i].xyz - a; float r = capA[i].w;
                float h = clamp(dot(p - a, ba) / dot(ba, ba), 0.0, 1.0);
                vec3 d = a + ba * h - p;
                if (length(d) < r * 1.3 + 0.02) continue;   // its own body part
                float l = max(length(d), r * 1.02);
                float o = clamp(dot(d / l, n), 0.0, 1.0) * r * r / (l * l);   // solid angle of the occluder, cosine weighted
                ao *= 1.0 - clamp(o * 1.4, 0.0, 0.95);
            }
        }
        start = end;
    }
    return ao;
}
float SphHit(vec3 ro, vec3 rd, vec3 c, float r) {
    vec3 oc = ro - c; float b = dot(oc, rd); float h = b * b - dot(oc, oc) + r * r;
    if (h < 0.0) return -1.0;
    return -b - sqrt(h);
}
float CapHit(vec3 ro, vec3 rd, vec3 pa, vec3 pb, float r) {
    vec3 ba = pb - pa, oa = ro - pa;
    float baba = dot(ba, ba), bard = dot(ba, rd), baoa = dot(ba, oa), rdoa = dot(rd, oa), oaoa = dot(oa, oa);
    float a = baba - bard * bard, b = baba * rdoa - baoa * bard, c = baba * oaoa - baoa * baoa - r * r * baba;
    float h = b * b - a * c, best = 1e9;
    if (a > 1e-7 && h >= 0.0) { float t = (-b - sqrt(h)) / a; float y = baoa + t * bard; if (t > 0.0 && y > 0.0 && y < baba) best = t; }
    float t1 = SphHit(ro, rd, pa, r); if (t1 > 0.0) best = min(best, t1);
    float t2 = SphHit(ro, rd, pb, r); if (t2 > 0.0) best = min(best, t2);
    return best < 1e8 ? best : -1.0;
}
float BoxHit(vec3 ro, vec3 rd, vec3 c, vec3 h, out vec3 n) {
    vec3 sd = vec3(abs(rd.x) < 1e-6 ? 1e-6 : rd.x, abs(rd.y) < 1e-6 ? 1e-6 : rd.y, abs(rd.z) < 1e-6 ? 1e-6 : rd.z);
    vec3 m = 1.0 / sd, o = ro - c, k = abs(m) * h;
    vec3 t1 = -m * o - k, t2 = -m * o + k;
    float tN = max(max(t1.x, t1.y), t1.z), tF = min(min(t2.x, t2.y), t2.z);
    n = vec3(0.0, 1.0, 0.0);
    if (tN > tF || tN <= 0.0) return -1.0;
    n = -sign(sd) * step(t1.yzx, t1.xyz) * step(t1.zxy, t1.xyz);
    return tN;
}
vec3 Sky(vec3 rd) {
    float h = clamp(rd.y, 0.0, 1.0);
    if (rd.y < 0.0) return ambBottom * 0.6;
    vec3 c = mix(skyHorizon, skyZenith, pow(h, 0.45));
    float m = max(dot(rd, normalize(-moonDir)), 0.0);
    c += keyColor * (0.02 * pow(m, 6.0) + 0.1 * pow(m, 80.0) + 30.0 * smoothstep(0.99985, 0.99992, m));
    return c;
}
vec3 ShadeHit(vec3 p, vec3 n, vec3 alb) {
    vec3 c = alb / PI * keyColor * max(dot(n, normalize(-moonDir)), 0.0);
    for (int i = 0; i < 2; i++) { vec3 d = torchPos[i] - p; float dist = length(d); c += alb / PI * torchCol[i] * max(dot(n, d / dist), 0.0) / (1.0 + dist * dist * 0.22); }
    return c + alb * Ambient(n);
}
// first thing a ray hits: 0 sky, 1 body part / brazier, 2 wall, 3 floor, 4 torch flame
vec3 RtReflect(vec3 p, vec3 N, vec3 V) {
    vec3 ro = p + N * 0.004, rd = reflect(-V, N);
    float best = 1e9; int kind = 0, idx = -1; vec3 n = vec3(0.0, 1.0, 0.0);
    if (rd.y < -1e-4) { float t = -ro.y / rd.y; if (t > 0.0) { best = t; kind = 3; } }
    if (wallsOn == 1) for (int w = 0; w < 3; w++) { vec3 wn; float t = BoxHit(ro, rd, WallC[w], WallH[w], wn); if (t > 0.0 && t < best) { best = t; kind = 2; n = wn; } }
    int start = 0;
    for (int g = 0; g < 3; g++) {
        int end = groupEnd[g];
        vec4 bs = groupBound[g];
        vec3 oc = ro - bs.xyz; float b = dot(oc, rd), h = b * b - dot(oc, oc) + bs.w * bs.w;
        if (bs.w > 0.0 && h > 0.0 && -b + sqrt(h) > 0.0)
            for (int i = start; i < end; i++) { float t = CapHit(ro, rd, capA[i].xyz, capB[i].xyz, capA[i].w); if (t > 0.0 && t < best) { best = t; kind = 1; idx = i; } }
        start = end;
    }
    for (int i = 0; i < 2; i++) { float t = SphHit(ro, rd, torchPos[i] - vec3(0.0, 0.08, 0.0), 0.13); if (t > 0.0 && t < best) { best = t; kind = 4; idx = i; } }
    if (kind == 0) return Sky(rd);
    if (kind == 4) return torchCol[idx] * 1.8;
    vec3 hp = ro + rd * best, alb;
    if (kind == 1) {
        vec3 a = capA[idx].xyz, ba = capB[idx].xyz - a;
        float hh = clamp(dot(hp - a, ba) / dot(ba, ba), 0.0, 1.0);
        n = normalize(hp - a - ba * hh); alb = capCol[idx].rgb;
    } else if (kind == 2) alb = pow(texture(wallTex, vec2((hp.x - hp.z) / 2.5, -hp.y / 2.5)).rgb, vec3(2.2));
    else { n = vec3(0.0, 1.0, 0.0); alb = vec3(0.07, 0.065, 0.06); }
    return mix(ShadeHit(hp, n, alb), fogColor, 1.0 - exp(-best * fogDensity));
}
)" R"(
vec3 RainRings(vec3 N, vec2 xz, float strength) {   // drops striking standing water: expanding rings
    vec2 cell = floor(xz * 6.0), f = fract(xz * 6.0) - 0.5;
    float ph = fract(time * 1.3 + Hash(cell));
    vec2 c = (vec2(Hash(cell + 3.1), Hash(cell + 7.7)) - 0.5) * 0.4;
    float d = length(f - c);
    float ring = sin((d - ph * 0.45) * 70.0) * (1.0 - ph) * smoothstep(0.45 * ph + 0.07, 0.45 * ph, d);
    vec2 g = (f - c) / max(d, 1e-3) * ring * 0.35 * strength;
    return normalize(N + vec3(g.x, 0.0, g.y));
}
//@CLOUDS
vec3 Finish(vec3 col) {   // aerial perspective; output stays linear HDR (exposure and tone mapping happen in post)
    float fd = length(viewPos - fragPos);
    return mix(col, fogColor, 1.0 - exp(-fd * fogDensity));
}

void main() {
    vec4 base = colDiffuse * fragColor;
    vec3 N = normalize(fragNormal);
    vec3 V = normalize(viewPos - fragPos);
    vec3 Lm = normalize(-moonDir);

    if (surfaceMode == 1) {
        // the stream: surface slope from the shallow-water simulation, plus the current's own fine ripples
        vec2 wuv = vec2((fragPos.x - waterRect.x) / (waterRect.z - waterRect.x), (-fragPos.z - waterRect.y) / (waterRect.w - waterRect.y));
        float inside = step(0.0, wuv.x) * step(wuv.x, 1.0) * step(0.0, wuv.y) * step(wuv.y, 1.0);
        vec4 ws = texture(waterTex, wuv) * inside;
        float cellW = (waterRect.z - waterRect.x) * waterTexel.x;
        float ex = (texture(waterTex, wuv + vec2(waterTexel.x, 0.0)).r - texture(waterTex, wuv - vec2(waterTexel.x, 0.0)).r) / (2.0 * cellW);
        float ez = (texture(waterTex, wuv + vec2(0.0, waterTexel.y)).r - texture(waterTex, wuv - vec2(0.0, waterTexel.y)).r) / (2.0 * cellW);
        vec3 Nw = normalize(vec3(-ex * inside * 1.5, 1.0, ez * inside * 1.5));   // render z is mirrored
        vec2 q = vec2(fragPos.x, fragPos.z - time * 0.22);   // the current drifts toward the camera
        Nw = normalize(Nw + vec3((Noise(q * 9.0 + vec2(0.0, time * 0.3)) - 0.5) * 0.09 + (Noise(q * 23.0 - vec2(time * 0.4, 0.0)) - 0.5) * 0.05, 0.0,
                                 (Noise(q * 9.0 + 17.0) - 0.5) * 0.09 + (Noise(q * 23.0 + 5.0) - 0.5) * 0.05));
        if (rain > 0.5) Nw = RainRings(Nw, fragPos.xz, 0.6);
        if (dot(Nw, V) < 0.02) Nw = normalize(Nw + V * 0.05);
        float NdV = max(dot(Nw, V), 0.0);
        float F = 0.02 + 0.98 * pow(1.0 - NdV, 5.0);
        vec3 refl = rtOn == 1 ? RtReflect(fragPos, Nw, V) : Sky(reflect(-V, Nw));
        vec3 spec = Brdf(Nw, V, Lm, vec3(0.0), 0.06, 0.0) * keyColor;
        vec3 light = keyColor * max(Lm.y, 0.0) * 0.08 + Ambient(vec3(0.0, 1.0, 0.0)) * 0.5;
        for (int i = 0; i < 2; i++) {
            vec3 d = torchPos[i] - fragPos; float dist = length(d);
            vec3 tc = torchCol[i] / (1.0 + dist * dist * 0.22);
            spec += Brdf(Nw, V, d / dist, vec3(0.0), 0.06, 0.0) * tc;
            light += tc * 0.12;
        }
        float blood = 1.0 - exp(-ws.g / 3e-5), bedBlood = 1.0 - exp(-ws.b / 6e-5);
        float T = exp(-(WaterDepth / max(NdV, 0.2)) * 2.5) * (1.0 - 0.9 * blood) * (1.0 - 0.6 * bedBlood);   // a slightly murky stream; blood clouds it
        vec3 inscatter = mix(vec3(0.05, 0.07, 0.065), vec3(0.5, 0.02, 0.016), max(blood, bedBlood * 0.6)) * light;
        float a = 1.0 - (1.0 - F) * T;
        vec3 c = (refl * F + spec + inscatter * (1.0 - F) * (1.0 - T)) / max(a, 0.001);
        finalColor = vec4(Finish(c + vec3(flash * 0.05)), clamp(a, 0.0, 1.0));
        return;
    }
    if (surfaceMode == 8) {
        // the open sea: Gerstner wave surface from the vertex shader, fine ripples, sky and sun reflected,
        // light through the crests, whitecaps, and the surf line breaking up into foam on the sloping sand
        float zw = -fragPos.z;
        float sandY = zw < 7.0 ? 0.0 : -(zw - 7.0) * 0.06;
        float d = max(fragPos.y - sandY, 0.0);
        float dist = length(viewPos - fragPos);
        vec2 q = fragPos.xz;
        vec3 Nw = normalize(fragNormal);
        Nw = normalize(Nw + vec3(Noise(q * 1.7 + time * vec2(0.3, 0.5)) - 0.5, 0.0, Noise(q * 1.9 - time * vec2(0.4, 0.2)) - 0.5) * 0.22 * exp(-dist * 0.004));
        // ripples and capillary waves riding on the swell, stretched across the wind; they fade with distance
        float near = exp(-dist * 0.03) * clamp(seaState, 0.3, 2.0);
        vec2 qa = q * vec2(5.0, 11.0) + vec2(time * 1.1, time * 0.4), qb = q * vec2(13.0, 21.0) - vec2(time * 1.7, time * 0.9);
        Nw = normalize(Nw + vec3(Noise(qa) - 0.5 + (Noise(qb) - 0.5) * 0.6, 0.0, Noise(qa + 31.0) - 0.5 + (Noise(qb + 17.0) - 0.5) * 0.6) * 0.16 * near);
        if (dot(Nw, V) < 0.02) Nw = normalize(Nw + V * 0.05);
        float NdV = max(dot(Nw, V), 0.0);
        float F = 0.02 + 0.98 * pow(1.0 - NdV, 5.0);
        vec3 Rr = reflect(-V, Nw); Rr.y = abs(Rr.y);
        vec3 refl = (rtOn == 1 && dist < 40.0) ? RtReflect(fragPos, Nw, V) : Sky(normalize(Rr));
        vec3 spec = Brdf(Nw, V, Lm, vec3(0.0), 0.05, 0.0) * keyColor * CloudShadow(fragPos, Lm);
        vec3 deep = vec3(0.004, 0.022, 0.032) * (ambTop * 3.0 + keyColor * max(Lm.y, 0.0) * 0.3);
        float sss = pow(max(dot(V, -Lm) * 0.5 + 0.5, 0.0), 5.0) * clamp(fragColor.g, 0.0, 1.0);
        deep += vec3(0.02, 0.13, 0.10) * keyColor * sss * 0.2;
        vec3 sand = vec3(0.55, 0.45, 0.32) * (keyColor * max(Lm.y, 0.05) * 0.3 + ambTop);
        vec3 body = mix(sand * vec3(0.7, 0.85, 0.85), deep, 1.0 - exp(-d * 2.5));
        float fn = Noise(q * 3.0 + vec2(0.0, time * 0.4)) * 0.6 + Noise(q * 9.0 - time * 0.3) * 0.4;
        float surf = smoothstep(0.35, 0.0, d);
        float foam = clamp(fragColor.r * 1.5 * seaState + surf * 1.2, 0.0, 1.0) * smoothstep(0.35, 0.65, fn + fragColor.r * 0.3 + surf * 0.3);
        // foam left behind after a crest or the break: a lacy web of bubbles that drifts and thins
        float lace = smoothstep(0.07, 0.0, abs(Noise(q * 2.3 + vec2(time * 0.05, time * 0.12)) - 0.5)) * 0.7
                   + smoothstep(0.05, 0.0, abs(Noise(q * 6.1 - vec2(time * 0.08, 0.0)) - 0.5)) * 0.5;
        float trail = clamp(surf * 1.4 + clamp(fragColor.r * 4.0, 0.0, 1.0) * 0.6 * seaState, 0.0, 1.0) * exp(-dist * 0.01);
        foam = max(foam, lace * trail * 0.8);
        vec3 foamCol = vec3(0.85) * (keyColor * max(Lm.y, 0.08) * 0.35 * CloudShadow(fragPos, Lm) + ambTop * 1.2);
        vec3 c = mix(body * (1.0 - F) + refl * F + spec, foamCol, foam);
        finalColor = vec4(Finish(c), clamp(1.0 - exp(-d * 8.0) + foam, 0.0, 1.0));
        return;
    }
    if (surfaceMode == 10) {
        // a sea of cloud far below the cliff, drifting; sunlit tops, darker hollows
        vec2 q = fragPos.xz * 0.0016 + vec2(time * 0.004, time * 0.0015);
        float n = Noise(q) * 0.5 + Noise(q * 2.7 + 5.0) * 0.3 + Noise(q * 7.1 + 9.0) * 0.2;
        float a = smoothstep(0.38, 0.62, n);
        vec3 c = mix(ambTop * 1.6 + keyColor * 0.12, vec3(1.0) * (keyColor * max(Lm.y, 0.1) * 0.55 + ambTop * 1.3), smoothstep(0.45, 0.8, n));
        finalColor = vec4(Finish(c), a * smoothstep(9000.0, 3000.0, length(viewPos - fragPos)));
        return;
    }

    vec3 albedo; float rough = roughness, ao = 1.0, metal = 0.0;
    if (useMaps > 0.5) {
        vec2 uv = fragUV * uvScale + uvOffset;
        vec4 tex0 = texture(texture0, uv);
        if (tex0.a < 0.45) discard;   // leaves, grass blades, rope: alpha-tested cut-outs
        albedo = pow(tex0.rgb, vec3(2.2)) * base.rgb;
        vec3 arm = texture(texture3, uv).rgb; ao = arm.r; rough = clamp(arm.g, 0.05, 1.0); metal = arm.b;
        vec3 tn = texture(texture2, uv).rgb * 2.0 - 1.0; if (normalGl < 0.5) tn.y = -tn.y;   // DirectX- or OpenGL-style normal map
        // tangent frame from screen-space derivatives (needs no mesh tangents; works on mirrored, scaled geometry)
        vec3 dp1 = dFdx(fragPos), dp2 = dFdy(fragPos); vec2 duv1 = dFdx(uv), duv2 = dFdy(uv);
        vec3 dp2perp = cross(dp2, N), dp1perp = cross(N, dp1);
        vec3 T = dp2perp * duv1.x + dp1perp * duv2.x, B = dp2perp * duv1.y + dp1perp * duv2.y;
        float m = max(dot(T, T), dot(B, B));
        if (m > 1e-20) { vec3 Nm = normalize(mat3(T * inversesqrt(m), B * inversesqrt(m), N) * tn); if (!any(isnan(Nm))) N = Nm; }
    } else albedo = pow(base.rgb, vec3(2.2));
    // surfaces seen from behind face the viewer; a smoothed normal that only tips slightly away at a grazing
    // angle (distant slopes, silhouettes) is bent back instead of flipped, which would turn it away from the light
    float nv0 = dot(N, V);
    if (nv0 < -0.3) N = -N;
    else if (nv0 < 0.02) N = normalize(N + V * (0.02 - nv0));
    // kilometres away, slopes smaller than a pixel only alias: haze flattens their shading as it does in reality
    N = normalize(mix(N, vec3(0.0, 1.0, 0.0), smoothstep(1500.0, 9000.0, length(viewPos - fragPos)) * 0.75));
    if (surfaceMode == 3) rough = fragUV.x;   // blood: roughness per stain (fresh and wet = glossy)
    float skinAmt = surfaceMode == 4 ? 1.0 : 0.0, clothAmt = surfaceMode == 5 ? 1.0 : 0.0, leafAmt = 0.0;
    if (surfaceMode == 12) {   // foliage clusters (needles, blossom): lacy, varied, translucent to the light behind
        vec3 q = fragPos * 16.0;
        float n = Noise(q.xy + q.z * 1.7) * 0.6 + Noise(q.yz * 2.3 + q.x) * 0.4;
        if (n < 0.40) discard;
        albedo *= 0.55 + 0.9 * n; rough = 0.75; leafAmt = 1.0;
    }
    if (surfaceMode == 6 || surfaceMode == 7) {   // skinned fighter: 6 body (skin texture + painted clothing), 7 hair / brows / lashes / eyes
        vec4 tex = texture(texture0, fragUV);
        if (surfaceMode == 7 && tex.a < 0.4) discard;
        albedo = pow(tex.rgb, vec3(2.2));
        base.a = 1.0;
        rough = 0.5;
        if (surfaceMode == 6) {
            float cl = fragColor.r, wr = fragColor.g;
            int reg = int(fragColor.b * 3.0 + 0.5);
            float bl = reg == 0 ? bloodCover4.x : reg == 1 ? bloodCover4.y : reg == 2 ? bloodCover4.z : bloodCover4.w;
            float br = reg == 0 ? bruise4.x : reg == 1 ? bruise4.y : reg == 2 ? bruise4.z : bruise4.w;
            albedo = mix(albedo, albedo * vec3(0.55, 0.36, 0.52), br * 0.55);          // bruising
            albedo = mix(albedo, albedo * 0.85 + vec3(0.06, 0.055, 0.05), pale * 0.4);  // blood loss: pallor
            albedo = mix(albedo, clothCol, cl);
            albedo = mix(albedo, wrapCol, wr);
            // blood runs in streaks and patches that spread as the cover grows, never a uniform coat
            float n = Noise(fragUV * vec2(55.0, 14.0)) * 0.6 + Noise(fragUV * 150.0) * 0.4;
            float bm = smoothstep(n - 0.04, n + 0.04, bl * 0.5) * 0.8;
            albedo = mix(albedo, vec3(0.42, 0.012, 0.012), bm);   // fresh blood on the skin: bright red
            clothAmt = max(cl, wr); skinAmt = 1.0 - clothAmt;
            rough = mix(mix(0.55, 0.8, clothAmt), 0.2, bm);
            // ground picked up rolling and lying on it: wet mud in smears, sand stuck in a grainy crust, snow in clumps
            float md = reg == 0 ? mud4.x : reg == 1 ? mud4.y : reg == 2 ? mud4.z : mud4.w;
            float sd = reg == 0 ? sand4.x : reg == 1 ? sand4.y : reg == 2 ? sand4.z : sand4.w;
            float sn = reg == 0 ? snow4.x : reg == 1 ? snow4.y : reg == 2 ? snow4.z : snow4.w;
            if (md + sd + sn > 0.0) {
                float n2 = Noise(fragUV * vec2(150.0, 70.0) + 4.0) * 0.5 + Noise(fragUV * 420.0 + 9.0) * 0.5;
                float mm = smoothstep(n2 - 0.05, n2 + 0.05, md * 0.6) * 0.85;
                albedo = mix(albedo, vec3(0.075, 0.052, 0.034), mm); rough = mix(rough, 0.32, mm);
                // sand: a dusting of separate grains that thickens into a crust where it is wet
                float crust = smoothstep(n2 - 0.06, n2 + 0.06, sd * 0.5 - 0.05);
                float sm = max(min(1.0, sd * 2.5) * 0.28, crust * 0.8) * (0.55 + 0.45 * Noise(fragUV * 900.0));
                albedo = mix(albedo, vec3(0.36, 0.29, 0.2) * (0.75 + 0.5 * Noise(fragUV * 3100.0)), sm); rough = mix(rough, 0.95, sm);
                float cm = smoothstep(n2 - 0.06, n2 + 0.06, sn * 0.5);
                albedo = mix(albedo, vec3(0.85, 0.87, 0.9), cm); rough = mix(rough, 0.7, cm);
                skinAmt *= 1.0 - max(mm, max(sm, cm)) * 0.8;
            }
        }
    }

)" R"(
    float groundSnow = 0.0;
    if (surfaceMode == 2 && groundOn == 2) {
        // the deformable ground: slope of the prints from the height field, the look of pressed material,
        // the snow layer, water standing in the prints, grass laid flat
        vec2 sz = groundRect.zw - groundRect.xy;
        vec2 g = vec2((fragPos.x - groundRect.x) / sz.x, (-fragPos.z - groundRect.y) / sz.y);
        float edge = clamp(min(min(g.x, 1.0 - g.x) * sz.x, min(g.y, 1.0 - g.y) * sz.y) / 0.8, 0.0, 1.0);
        vec4 s = texture(groundTex, g);
        float cell = sz.x * groundTexel.x;
        float hx = dot(texture(groundTex, g + vec2(groundTexel.x, 0.0)).rg - texture(groundTex, g - vec2(groundTexel.x, 0.0)).rg, vec2(1.0));
        float hz = dot(texture(groundTex, g + vec2(0.0, groundTexel.y)).rg - texture(groundTex, g - vec2(0.0, groundTexel.y)).rg, vec2(1.0));
        vec2 grad = vec2(hx, hz) / (2.0 * cell) * edge;
        vec3 Ng = normalize(vec3(-grad.x, 1.0, grad.y));
        N = normalize(N + vec3(-grad.x, 0.0, grad.y));
        float press = clamp(-s.r / 0.015, 0.0, 1.0) * edge, heap = clamp(s.r / 0.008, 0.0, 1.0) * edge;
        if (groundSurf == 7) { albedo *= (1.0 - 0.3 * press) * (1.0 + 0.1 * heap); rough = mix(rough, rough * 0.8, press); }   // sand: damp underneath, loose and dry on the rim
        else if (groundSurf == 9) { albedo *= 1.0 - 0.15 * press; rough = mix(rough, 0.22, press); }                           // mud: squeezed slick
        else if (groundSurf == 1 || groundSurf == 2) albedo *= 1.0 - 0.15 * press;                                            // dirt, gravel: compacted
        else if (groundSurf == 8) { albedo *= mix(vec3(1.0), vec3(0.84, 0.89, 0.97), press); rough = mix(rough, 0.45, press); }   // snow packs to blue-grey ice
        else if (groundSurf == 0) { float f = s.a * edge; albedo *= 1.0 + 0.35 * f; rough = mix(rough, 0.5, f * 0.5); }      // grass laid flat shows its paler sides
        groundSnow = smoothstep(0.0005, 0.006, s.g) * edge;
        if (groundSnow > 0.0) {
            albedo = mix(albedo, vec3(0.82, 0.84, 0.88), groundSnow); rough = mix(rough, 0.65, groundSnow); metal *= 1.0 - groundSnow;
            N = normalize(mix(N, Ng, groundSnow));
        }
        float pool = smoothstep(0.0003, 0.002, s.b) * edge;
        if (pool > 0.0) {
            vec3 Np = vec3(0.0, 1.0, 0.0);
            if (rain > 0.5) Np = RainRings(Np, fragPos.xz, 1.0);
            N = normalize(mix(N, Np, pool)); rough = mix(rough, 0.03, pool); albedo *= 1.0 - 0.35 * pool;
            if (groundSurf == 9 || groundSurf == 1) albedo = mix(albedo, vec3(0.09, 0.065, 0.04), pool * 0.6);   // muddy water
        }
)" R"(
        // blood on the floor (the liquid film simulation): a soaked-in stain, dried crust at the thin edges, and the film
        // itself: deep red and glossy, lying flat over the texture of the floor, darker and duller as it clots, lighter,
        // pinker and more see-through where rain has thinned it
        vec4 L = texture(liquidTex, g);
        float st = smoothstep(0.00002, 0.0005, L.g) * edge;
        albedo = mix(albedo, mix(albedo * vec3(0.55, 0.06, 0.05), vec3(0.32, 0.012, 0.01), 0.5), st);   // soaked in: red stain
        rough = mix(rough, min(1.0, rough + 0.1), st);
        float cr = smoothstep(0.000004, 0.00004, L.a) * edge;
        albedo = mix(albedo, vec3(0.2, 0.02, 0.016), cr * 0.85); rough = mix(rough, 0.55, cr);   // dried crust: dark red
        // the film is smoothed over the neighbouring cells and its rim broken up a little, as a real pinned edge is
        vec2 o = groundTexel * 0.7;
        float bb = 0.4 * L.r + 0.15 * (texture(liquidTex, g + vec2(o.x, o.y)).r + texture(liquidTex, g + vec2(-o.x, o.y)).r + texture(liquidTex, g + vec2(o.x, -o.y)).r + texture(liquidTex, g + vec2(-o.x, -o.y)).r);
        float rim = (Noise(fragPos.xz * 45.0) - 0.5) * 0.0003 + (Noise(fragPos.xz * 9.0) - 0.5) * 0.0003;
        float film = smoothstep(0.00005, 0.0004, bb + rim * clamp(bb / 0.0008, 0.0, 1.0)) * edge;   // thin smears show too, translucent
        if (film > 0.0) {
            float dil = clamp(s.b / max(L.r + s.b, 1e-7), 0.0, 1.0);
            float clot = smoothstep(300.0, 900.0, L.b);   // it stays bright for minutes, darkening as it clots
            // blood absorbs nearly all light within a millimetre: a pool is near black-red, only thin edges show bright red
            float thick = smoothstep(0.0003, 0.0015, bb);
            // fresh blood is a bright, saturated red (oxygenated haemoglobin); a deep pool is a richer crimson, clotting darker
            vec3 bc = mix(vec3(0.62, 0.02, 0.018), vec3(0.36, 0.008, 0.007), thick);
            bc = mix(bc, bc * vec3(0.55, 0.7, 0.7), clot);
            bc = mix(bc, vec3(0.45, 0.09, 0.07), dil * 0.75);
            float opa = clamp(1.0 - exp(-bb / 0.00012), 0.0, 1.0) * (1.0 - 0.55 * dil);
            albedo = mix(albedo, bc, film * opa);
            rough = mix(rough, mix(0.03, 0.3, clot), film);
            N = normalize(mix(N, vec3(0.0, 1.0, 0.0), film));
            metal *= 1.0 - film;
            ao = mix(ao, 1.0, film * smoothstep(0.0002, 0.001, bb));   // the liquid fills the grooves and grout: a smooth, solid surface
        }
    }
    if (surfaceMode == 2) {
        // rain: porous materials darken as their pores fill, then a film of water makes them glossy;
        // dense, smooth ones collect standing water in their hollows
        float w = wetness;
        albedo *= mix(1.0, 0.5, w * porosity);
        rough = mix(rough, 0.2, w * (0.85 - porosity * 0.4));
        if (puddles > 0.0 && w > 0.3) {
            float hollow = (1.0 - ao) * 1.6 + Noise(fragPos.xz * 1.3) * 0.7;
            float pud = smoothstep(0.55, 0.8, hollow * puddles * w + w * puddles * 0.1);
            if (pud > 0.0) {
                vec3 Np = vec3(0.0, 1.0, 0.0);
                if (rain > 0.5) Np = RainRings(Np, fragPos.xz, 1.0);
                N = normalize(mix(N, Np, pud)); rough = mix(rough, 0.03, pud); albedo *= 1.0 - 0.25 * pud;
            }
        }
        if (snowCover > 0.0) {
            float s = snowCover * smoothstep(0.4, 0.9, N.y) * smoothstep(0.1, 0.6, Noise(fragPos.xz * 3.0) * 0.5 + ao * 0.6 + snowCover * 0.4 - 0.2);
            albedo = mix(albedo, vec3(0.8, 0.82, 0.86), s); rough = mix(rough, 0.6, s); N = normalize(mix(N, vec3(0.0, 1.0, 0.0), s)); metal *= 1.0 - s;
        }
    }
    if (debugMode == 2) { finalColor = vec4(pow(albedo, vec3(1.0 / 2.2)), 1.0); return; }
    if (debugMode == 3) { finalColor = vec4(N * 0.5 + 0.5, 1.0); return; }

    vec3 P = fragPos;
    float NdV = max(dot(N, V), 1e-3);
    if (length(viewPos - P) > 1500.0) {
        // kilometres away only sunlight, skylight and haze are visible: shade simply and stably
        vec3 far = albedo * (keyColor * max(dot(N, Lm), 0.0) / PI * CloudShadow(P, Lm) + Ambient(N));   // cloud shadows sweep over the hills
        finalColor = vec4(Finish(far), 1.0);
        return;
    }
    float shKey = 1.0, aoRt = 1.0;
    if (rtOn == 1) {
        // sun / moon: the fighters' real silhouettes from the shadow map, everything else ray traced
        if (dot(N, Lm) > -0.3) shKey = RtShadow(P + N * 0.02, Lm, 25.0, keyTan, -1, fighterShadowMap == 0);
        if (fighterShadowMap == 1 && debugMode != 1) shKey *= mix(ShadowMap(N), 1.0, smoothstep(0.05, 0.3, keyTan));
        aoRt = RtAO(P, N);
    }
    else if (debugMode != 1) shKey = ShadowMap(N);
    shKey *= CloudShadow(P, Lm);   // the shadows of the clouds drifting over
    // direct light: the sun or moon, then both torches (each with its own ray-traced shadow)
    vec3 lightCol[3]; vec3 lightDir[3]; float lightSh[3];
    lightCol[0] = keyColor; lightDir[0] = Lm; lightSh[0] = shKey;
    for (int i = 0; i < 2; i++) {
        vec3 d = torchPos[i] - P; float dist = length(d);
        lightDir[i + 1] = d / dist; lightCol[i + 1] = dist < 60.0 ? torchCol[i] / (1.0 + dist * dist * 0.22) : vec3(0.0);   // a torch lights nothing kilometres away
        lightSh[i + 1] = (rtOn == 1 && dist < 60.0 && dot(N, lightDir[i + 1]) > -0.3) ? RtShadow(P + N * 0.02, lightDir[i + 1], dist - 0.15, 0.12 / dist, selfGroup, true) : 1.0;   // flame ~25 cm across
    }
    vec3 col = vec3(0.0);
    for (int i = 0; i < 3; i++) {
        vec3 L = lightDir[i], Li = lightCol[i] * lightSh[i];
        float NdL = dot(N, L);
        col += Brdf(N, V, L, albedo, rough, metal) * Li;
        if (skinAmt > 0.0) {   // skin: light scatters under the surface and comes out reddened past the terminator
            float wrap = max(0.0, (NdL + 0.5) / 1.5) - max(0.0, NdL);
            col += albedo * Li * wrap * vec3(0.6, 0.2, 0.12) / PI * skinAmt;
        }
        if (clothAmt > 0.0) col += Li * max(NdL, 0.0) * pow(1.0 - NdV, 4.0) * mix(albedo, vec3(1.0), 0.3) * 0.35 * clothAmt;   // cloth sheen: fibres catch grazing light
        if (leafAmt > 0.0) col += albedo * Li * max(-NdL, 0.0) * 0.35;   // light shining through leaves and petals
    }
    // image-based ambient: diffuse from the sky hemisphere, specular from the traced reflection or the sky
    float occ = ao * aoRt;
    vec3 F0 = mix(vec3(0.04), albedo, metal);
    vec3 envSpec = EnvBRDF(F0, rough, NdV);
    col += (1.0 - envSpec) * (1.0 - metal) * albedo * Ambient(N) * occ;
    vec3 R = reflect(-V, N);
    vec3 envLight = Ambient(R);
    if (rough < 0.5) {
        vec3 sharp = rtOn == 1 ? RtReflect(P, N, V) : Sky(R);
        envLight = mix(sharp, envLight, smoothstep(0.08, 0.5, rough));
    }
    col += envSpec * envLight * occ;
    col += albedo * flash;
    vec3 outc = Finish(col);
    if (any(isnan(outc)) || any(isinf(outc))) outc = vec3(0.0);   // never let one bad pixel poison blending, bloom and the tone map
    // opaque surfaces write alpha 1; only blood decals are partly transparent here
    finalColor = vec4(outc, surfaceMode == 3 ? clamp(base.a, 0.0, 1.0) : 1.0);
})";

    // ---- full-screen passes (raylib's default vertex shader feeds fragTexCoord)
    const char* kNoise = R"(
float Hash(vec2 p) { return fract(sin(dot(p, vec2(127.1, 311.7))) * 43758.5453); }
float Noise(vec2 p) { vec2 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);
    return mix(mix(Hash(i), Hash(i + vec2(1.0, 0.0)), f.x), mix(Hash(i + vec2(0.0, 1.0)), Hash(i + vec2(1.0, 1.0)), f.x), f.y); }
float Fbm(vec2 p) { float s = 0.0, a = 0.5; for (int i = 0; i < 5; i++) { s += a * Noise(p); p = p * 2.03 + 17.0; a *= 0.5; } return s; }
)";

    // the cloud field, shared by the sky (where the clouds are) and every lit surface (where their shadows fall):
    // a fractal map over the ground plane, drifting with the wind, thresholded by the weather's cloud cover
    const char* kCloudFns = R"(
uniform float cloudCover; uniform vec2 cloudDrift; uniform float cloudBase;
float CHash(vec2 p) { vec3 q = fract(vec3(p.xyx) * 0.1031); q += dot(q, q.yzx + 33.33); return fract((q.x + q.y) * q.z); }
float CNoise(vec2 p) { vec2 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);
    return mix(mix(CHash(i), CHash(i + vec2(1.0, 0.0)), f.x), mix(CHash(i + vec2(0.0, 1.0)), CHash(i + vec2(1.0, 1.0)), f.x), f.y); }
float CloudMap(vec2 xz) {
    vec2 p = (xz + cloudDrift) * 0.00019; float s = 0.0, a = 0.5;
    for (int i = 0; i < 5; i++) { s += a * CNoise(p); p = p * 2.07 + vec2(13.1, 7.7); a *= 0.5; }
    return s / 0.97;
}
float CloudCov(float m) { float t = mix(0.72, 0.2, cloudCover); return smoothstep(t, t + 0.12, m); }
// share of the sun's light that gets through the clouds to this point
float CloudShadow(vec3 P, vec3 L) {
    if (cloudCover < 0.03 || L.y < 0.03) return 1.0;
    vec2 q = P.xz + L.xz / L.y * max(cloudBase - P.y, 0.0);
    return 1.0 - CloudCov(CloudMap(q)) * 0.88;
}
)";

    // volumetric clouds, ray marched at half resolution: fair-weather cumulus with flat bases and rounded
    // tops, a grey layer when it clouds over, towering storm cloud; each sample lit by the sun through the
    // cloud toward it (Beer's law, with a multiple-scattering term and forward-scattering silver linings)
    const char* kCloudFS = R"(
in vec2 fragTexCoord; in vec4 fragColor; out vec4 finalColor;
uniform vec2 res; uniform vec3 camFwd; uniform vec3 camRight; uniform vec3 camUp; uniform vec2 tanHalf; uniform vec3 camPos;
uniform vec3 keyDirTo; uniform vec3 keyColor; uniform vec3 skyZenith; uniform vec3 skyHorizon; uniform vec3 ambBottom;
uniform float cloudDark; uniform float cloudTop; uniform float time; uniform float flashL;
float H3(vec3 p) { p = fract(p * 0.1031); p += dot(p, p.zyx + 31.32); return fract((p.x + p.y) * p.z); }
float N3(vec3 p) {   // trilinear 3D value noise
    vec3 i = floor(p), f = fract(p); f = f * f * (3.0 - 2.0 * f);
    return mix(mix(mix(H3(i), H3(i + vec3(1, 0, 0)), f.x), mix(H3(i + vec3(0, 1, 0)), H3(i + vec3(1, 1, 0)), f.x), f.y),
               mix(mix(H3(i + vec3(0, 0, 1)), H3(i + vec3(1, 0, 1)), f.x), mix(H3(i + vec3(0, 1, 1)), H3(i + vec3(1, 1, 1)), f.x), f.y), f.z);
}
float Density(vec3 p, bool detail) {
    float h = (p.y - cloudBase) / (cloudTop - cloudBase);
    if (h < 0.0 || h > 1.0) return 0.0;
    vec2 warp = detail ? (vec2(N3(p * 0.0011 + 3.1), N3(p * 0.0011 + 7.9)) - 0.5) * 700.0 : vec2(0.0);   // no straight walls
    float c = CloudCov(CloudMap(p.xz + warp) - 0.16 * h * (1.0 - smoothstep(0.65, 0.95, cloudCover)));   // heaped cumulus narrow into domes as they rise
    if (c < 0.01) return 0.0;
    float ovc = smoothstep(0.65, 0.95, cloudCover);
    float top = mix(0.3, 1.0, c);
    float cum = smoothstep(0.0, 0.06, h) * (1.0 - smoothstep(top * 0.5, top, h));   // flat base, billowing top
    float lay = smoothstep(0.0, 0.15, h) * (1.0 - smoothstep(0.5, 1.0, h));          // stratiform layer
    float d = c * mix(cum, lay, ovc);
    if (!detail || d < 0.01) return d;
    vec3 q = vec3(p.x + cloudDrift.x, p.y + time * 0.6, p.z + cloudDrift.y) * 0.0007;   // the billows churn slowly
    float det = N3(q) * 0.62 + N3(q * 3.3 + 1.7) * 0.38;
    return clamp(d * 1.5 - (1.0 - det) * 0.62 * (1.0 - h * 0.3), 0.0, 1.0);
}
float HG(float mu, float g) { float g2 = g * g; return (1.0 - g2) / (12.566 * pow(1.0 + g2 - 2.0 * g * mu, 1.5)); }
void main() {
    vec2 ndc = gl_FragCoord.xy / res * 2.0 - 1.0;
    vec3 rd = normalize(camFwd + ndc.x * tanHalf.x * camRight + ndc.y * tanHalf.y * camUp);
    if (rd.y < 0.012 || cloudCover < 0.02) { finalColor = vec4(0.0, 0.0, 0.0, 1.0); return; }
    float t0 = max((cloudBase - camPos.y) / rd.y, 0.0), t1 = (cloudTop - camPos.y) / rd.y;
    t1 = min(t1, t0 + 16000.0);
    const int STEPS = 56;
    float dt = (t1 - t0) / float(STEPS);
    float t = t0 + dt * fract(52.9829 * fract(dot(gl_FragCoord.xy, vec2(0.06711, 0.00584))));   // interleaved gradient noise: dither without grain
    vec3 L = keyDirTo; float mu = dot(rd, L);
    float phase = mix(HG(mu, 0.75), HG(mu, -0.25), 0.4);
    float sigma = 0.006 * (1.0 + 1.5 * cloudDark);
    float lightUp = max(L.y, 0.0);
    vec3 acc = vec3(0.0); float T = 1.0;
    for (int i = 0; i < STEPS; i++) {
        vec3 p = camPos + rd * t;
        float d = Density(p, true);
        if (d > 0.003) {
            float od = 0.0, s0 = 0.0;
            for (int j = 0; j < 4; j++) { float s1 = 80.0 * pow(2.2, float(j)); od += Density(p + L * (s0 + s1) * 0.5, false) * (s1 - s0); s0 = s1; }
            float h = clamp((p.y - cloudBase) / (cloudTop - cloudBase), 0.0, 1.0);
            float sun = exp(-od * sigma) * phase * 7.0 + exp(-od * sigma * 0.2) * 0.32;   // direct + multiply scattered
            vec3 amb = mix(ambBottom * 0.9 + skyHorizon * 0.15, skyZenith * 0.9 + skyHorizon * 0.3, h);
            vec3 S = keyColor * sun * smoothstep(-0.05, 0.08, L.y) + amb * (1.0 - 0.45 * cloudDark) + flashL * vec3(2.2, 2.4, 3.0) * d;
            float a = 1.0 - exp(-d * sigma * dt);
            acc += T * a * S * (1.0 - 0.55 * cloudDark);
            T *= 1.0 - a;
            if (T < 0.01) break;
        }
        t += dt;
    }
    // far clouds sink into the haze of the horizon
    float fade = exp(-t0 / 50000.0);
    vec3 haze = mix(skyHorizon, skyZenith, 0.3);
    acc = acc * fade + haze * (1.0 - T) * (1.0 - fade);
    finalColor = vec4(acc, T);
}
)";

    // sky dome: sky gradient from the preset, forward-scattering glow and disc of the sun or moon,
    // stars, the volumetric clouds over them (texture0, half resolution), and hazy far hills
    const char* kSkyFS = R"(
in vec2 fragTexCoord; in vec4 fragColor; out vec4 finalColor;
uniform sampler2D texture0;
uniform vec2 res; uniform vec3 camFwd; uniform vec3 camRight; uniform vec3 camUp; uniform vec2 tanHalf;
uniform vec3 keyDirTo; uniform vec3 keyColor; uniform vec3 skyZenith; uniform vec3 skyHorizon; uniform vec3 fogColor;
uniform float stars; uniform float clouds; uniform float time; uniform float discGain;
void main() {
    vec2 ndc = gl_FragCoord.xy / res * 2.0 - 1.0;
    vec3 rd = normalize(camFwd + ndc.x * tanHalf.x * camRight + ndc.y * tanHalf.y * camUp);
    float h = max(rd.y, 0.0);
    // the horizon glows warmest toward the sun; away from it the sky stays cooler and bluer
    float sunSide = dot(normalize(rd.xz + 1e-5), normalize(keyDirTo.xz + 1e-5)) * 0.5 + 0.5;
    vec3 horizon = mix(mix(skyHorizon, skyZenith, 0.6) * 0.85, skyHorizon, sunSide * sunSide);
    vec3 c = mix(horizon, skyZenith, pow(h, 0.45));
    float mu = max(dot(rd, keyDirTo), 0.0);
    c += keyColor * (0.02 * pow(mu, 6.0) + 0.1 * pow(mu, 80.0));
    c += keyColor * discGain * smoothstep(0.99985, 0.99992, mu);
    if (stars > 0.0) {
        vec2 sp = vec2(atan(rd.x, rd.z), asin(clamp(rd.y, -1.0, 1.0))) * 160.0;
        float s = Hash(floor(sp));
        float tw = 0.6 + 0.4 * sin(time * 3.0 + s * 50.0);
        c += vec3(0.9, 0.95, 1.0) * stars * step(0.985, s) * smoothstep(0.3, 0.0, length(fract(sp) - 0.5)) * tw * 0.12 * smoothstep(0.0, 0.15, h);
    }
    if (clouds > 0.0) {   // the clouds hide what is behind them (the sun's disc too) and add their own light
        vec4 cl = texture(texture0, gl_FragCoord.xy / res);
        c = c * cl.a + cl.rgb;
    }
    // far mountains (hazy, lit by the sky) and a nearer, darker wooded ridge
    float az = atan(rd.x, -rd.z);   // 0 straight ahead: the wrap-around seam sits behind the camera
    float far = 0.075 + 0.07 * Fbm(vec2(az * 2.5, 1.7)) + 0.015 * Fbm(vec2(az * 12.0, 3.1));
    if (rd.y < far) c = mix(c, mix(horizon, fogColor, 0.5) * 0.62, 0.85);
    float near = 0.055 + 0.035 * Fbm(vec2(az * 6.0, 7.3)) + 0.012 * Noise(vec2(az * 140.0, 2.0));   // tree crowns
    if (rd.y < near) c = mix(fogColor * 0.25 + skyZenith * 0.15, c, 0.25);
    c = max(c, vec3(0.0));
    finalColor = vec4(c, 1.0);
})";

    // bloom: 13-tap downsample and 3x3 tent upsample (the Call of Duty: Advanced Warfare method)
    const char* kDownFS = R"(
in vec2 fragTexCoord; in vec4 fragColor; out vec4 finalColor; uniform sampler2D texture0; uniform vec2 texel;
vec3 S(vec2 o) { return min(texture(texture0, fragTexCoord + o * texel).rgb, vec3(64.0)); }
void main() {
    vec3 a = S(vec2(-2, 2)), b = S(vec2(0, 2)), c = S(vec2(2, 2)), d = S(vec2(-2, 0)), e = S(vec2(0, 0)), f = S(vec2(2, 0));
    vec3 g = S(vec2(-2, -2)), h = S(vec2(0, -2)), i = S(vec2(2, -2)), j = S(vec2(-1, 1)), k = S(vec2(1, 1)), l = S(vec2(-1, -1)), m = S(vec2(1, -1));
    finalColor = vec4(e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125, 1.0);
})";
    const char* kUpFS = R"(
in vec2 fragTexCoord; in vec4 fragColor; out vec4 finalColor; uniform sampler2D texture0; uniform vec2 texel;
vec3 S(vec2 o) { return texture(texture0, fragTexCoord + o * texel).rgb; }
void main() {
    vec3 s = S(vec2(0, 0)) * 4.0 + (S(vec2(0, 1)) + S(vec2(1, 0)) + S(vec2(0, -1)) + S(vec2(-1, 0))) * 2.0
           + S(vec2(1, 1)) + S(vec2(-1, 1)) + S(vec2(1, -1)) + S(vec2(-1, -1));
    finalColor = vec4(s / 16.0, 1.0);
})";

    // composite: bloom, torchlight scattered by the air (analytic in-scattering along each view ray up
    // to the depth buffer), exposure, Khronos PBR Neutral tone mapping (keeps base colours true and
    // saturated instead of greying them), a gentle grade, vignette and film grain
    const char* kCompositeFS = R"(
in vec2 fragTexCoord; in vec4 fragColor; out vec4 finalColor;
uniform sampler2D texture0; uniform sampler2D bloomTex; uniform sampler2D depthTex;
uniform float exposure; uniform float bloomStrength; uniform float scatter; uniform float saturation; uniform float contrast; uniform float time;
uniform vec3 camPos; uniform vec3 camFwd; uniform vec3 camRight; uniform vec3 camUp; uniform vec2 tanHalf; uniform vec2 res;
uniform vec3 torchPos[2]; uniform vec3 torchCol[2]; uniform vec2 nearFar;
vec3 PbrNeutral(vec3 color) {
    const float startCompression = 0.8 - 0.04, desaturation = 0.15;
    float x = min(color.r, min(color.g, color.b));
    float offset = x < 0.08 ? x - 6.25 * x * x : 0.04;
    color -= offset;
    float peak = max(color.r, max(color.g, color.b));
    if (peak < startCompression) return color;
    const float d = 1.0 - startCompression;
    float newPeak = 1.0 - d * d / (peak + d - startCompression);
    color *= newPeak / peak;
    float g = 1.0 - 1.0 / (desaturation * (peak - newPeak) + 1.0);
    return mix(color, vec3(newPeak), g);
}
vec3 ToSrgb(vec3 c) { return mix(c * 12.92, 1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, c)); }
void main() {
    vec2 uv = fragTexCoord;
    vec3 hdr = texture(texture0, uv).rgb;
    if (any(isnan(hdr)) || any(isinf(hdr))) hdr = vec3(0.0);
    hdr = mix(hdr, texture(bloomTex, uv).rgb / 6.0, bloomStrength);
    float dz = texture(depthTex, uv).r;
    float n = nearFar.x, f = nearFar.y;
    float z = (2.0 * n * f) / (f + n - (2.0 * dz - 1.0) * (f - n));
    vec2 ndc = uv * 2.0 - 1.0;
    vec3 dir = normalize(camFwd + ndc.x * tanHalf.x * camRight + ndc.y * tanHalf.y * camUp);
    float t = min(z / max(dot(dir, camFwd), 0.05), 60.0);
    vec3 scat = vec3(0.0);
    for (int i = 0; i < 2; i++) {   // integral of 1/r^2 along the ray, closed form
        vec3 to = torchPos[i] - camPos; float b = dot(to, dir); float hh = sqrt(max(dot(to, to) - b * b, 1e-4));
        scat += torchCol[i] * (atan((t - b) / hh) + atan(b / hh)) / hh;
    }
    hdr += scat * scatter * 4.5 / (4.0 * 3.14159);
    vec3 c = PbrNeutral(max(hdr * exposure, 0.0));
    float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
    c = max(mix(vec3(l), c, saturation), 0.0);
    c = mix(c, c * c * (3.0 - 2.0 * c), contrast);
    c *= 1.0 - 0.28 * dot(ndc * vec2(0.8, 0.6), ndc * vec2(0.8, 0.6));
    c = ToSrgb(clamp(c, 0.0, 1.0));
    float grain = fract(sin(dot(uv * res + fract(time * 13.7) * 91.0, vec2(12.9898, 78.233))) * 43758.5453) - 0.5;
    finalColor = vec4(c + grain * (1.5 / 255.0), 1.0);
})";

    // FXAA (rendering into a float target bypasses the window's MSAA)
    const char* kFxaaFS = R"(
in vec2 fragTexCoord; in vec4 fragColor; out vec4 finalColor; uniform sampler2D texture0; uniform vec2 rcp;
float Lum(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
void main() {
    vec2 uv = fragTexCoord;
    vec3 nw = texture(texture0, uv + vec2(-1.0, -1.0) * rcp).rgb, ne = texture(texture0, uv + vec2(1.0, -1.0) * rcp).rgb;
    vec3 sw = texture(texture0, uv + vec2(-1.0, 1.0) * rcp).rgb, se = texture(texture0, uv + vec2(1.0, 1.0) * rcp).rgb;
    vec3 m = texture(texture0, uv).rgb;
    float lnw = Lum(nw), lne = Lum(ne), lsw = Lum(sw), lse = Lum(se), lm = Lum(m);
    float lmin = min(lm, min(min(lnw, lne), min(lsw, lse))), lmax = max(lm, max(max(lnw, lne), max(lsw, lse)));
    vec2 dir = vec2(-((lnw + lne) - (lsw + lse)), (lnw + lsw) - (lne + lse));
    float reduce = max((lnw + lne + lsw + lse) * 0.03125, 1.0 / 128.0);
    float rcpMin = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * rcpMin, vec2(-8.0), vec2(8.0)) * rcp;
    vec3 a = 0.5 * (texture(texture0, uv + dir * (1.0 / 3.0 - 0.5)).rgb + texture(texture0, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    vec3 b = a * 0.5 + 0.25 * (texture(texture0, uv - dir * 0.5).rgb + texture(texture0, uv + dir * 0.5).rgb);
    float lb = Lum(b);
    finalColor = vec4((lb < lmin || lb > lmax) ? a : b, 1.0);
})";

    // particles in the HDR scene: sRGB colour to linear, scaled (flames above 1 so they bloom)
    const char* kGlowFS = R"(
in vec2 fragTexCoord; in vec4 fragColor; out vec4 finalColor; uniform sampler2D texture0; uniform vec4 colDiffuse; uniform float intensity;
void main() { vec4 t = texture(texture0, fragTexCoord) * fragColor * colDiffuse; finalColor = vec4(pow(t.rgb, vec3(2.2)) * intensity, t.a); })";

    // ---- lighting presets (linear radiance; exposure brings each to a natural brightness)
    struct Lighting {
        const char* name;
        Vector3 keyFrom;            // world direction toward the sun / moon
        Vector3 keyColor; float keyTan;   // radiance, and angular size (soft shadows when overcast)
        Vector3 ambTop, ambBottom, fogColor, skyZenith, skyHorizon;
        float fogDensity, exposure, torch, stars, clouds, discGain, scatter;
    };
    const Lighting kLighting[] = {
        //  name        key from (x left-right, y up, z away)  key colour                     tan     sky above                  ground bounce               fog / haze                   zenith                       horizon                     fogD    expo  torch stars clouds disc  scatter
        { "night",    { -0.62f, 0.55f, -0.36f }, { 0.50f, 0.62f, 1.00f }, 0.0047f, { 0.020f, 0.032f, 0.070f }, { 0.010f, 0.008f, 0.007f }, { 0.010f, 0.014f, 0.028f }, { 0.002f, 0.004f, 0.014f }, { 0.012f, 0.018f, 0.040f }, 0.0002f, 2.4f, 1.0f, 1.0f, 0.6f, 60.0f, 0.007f },
        { "sunset",   { -0.88f, 0.20f, -0.32f }, { 5.20f, 2.40f, 0.95f }, 0.0047f, { 0.32f, 0.34f, 0.55f }, { 0.20f, 0.12f, 0.07f }, { 0.75f, 0.48f, 0.38f }, { 0.10f, 0.15f, 0.38f }, { 1.30f, 0.62f, 0.32f }, 0.00012f, 0.70f, 0.55f, 0.15f, 0.8f, 40.0f, 0.012f },
        { "day",      { -0.50f, 0.78f, -0.38f }, { 7.50f, 7.00f, 6.30f }, 0.0047f, { 0.42f, 0.58f, 0.95f }, { 0.30f, 0.26f, 0.21f }, { 0.62f, 0.74f, 0.95f }, { 0.16f, 0.32f, 0.80f }, { 0.70f, 0.82f, 1.00f }, 0.00006f, 0.50f, 0.25f, 0.0f, 0.7f, 25.0f, 0.004f },
        { "overcast", { -0.30f, 0.90f, -0.25f }, { 1.60f, 1.65f, 1.75f }, 0.35f,   { 0.55f, 0.58f, 0.66f }, { 0.25f, 0.24f, 0.23f }, { 0.55f, 0.58f, 0.64f }, { 0.42f, 0.45f, 0.52f }, { 0.62f, 0.64f, 0.68f }, 0.0015f, 0.85f, 0.45f, 0.0f, 1.8f, 0.0f, 0.010f },
        { "storm",    { -0.30f, 0.90f, -0.25f }, { 0.45f, 0.50f, 0.62f }, 0.35f,   { 0.11f, 0.12f, 0.15f }, { 0.05f, 0.05f, 0.05f }, { 0.08f, 0.09f, 0.11f }, { 0.06f, 0.065f, 0.08f }, { 0.10f, 0.11f, 0.13f }, 0.003f, 2.2f, 1.0f, 0.0f, 2.0f, 0.0f, 0.010f },
        { "sunrise",  {  0.18f, 0.10f,  0.98f }, { 5.80f, 3.10f, 1.60f }, 0.0047f, { 0.30f, 0.36f, 0.58f }, { 0.24f, 0.16f, 0.11f }, { 0.85f, 0.62f, 0.52f }, { 0.16f, 0.26f, 0.58f }, { 1.45f, 0.78f, 0.46f }, 0.0001f, 0.68f, 0.5f, 0.05f, 0.7f, 45.0f, 0.010f },
    };
    constexpr int kLightingCount = sizeof(kLighting) / sizeof(kLighting[0]);

    // the weather over a lighting preset: as the sky clouds over the sun is hidden (a dim, soft key light), the sky's
    // light turns into a grey dome (brighter than blue sky by day, then darker as the cloud thickens), the haze thickens,
    // and fog closes everything in. The eye adapts, so exposure rises with it.
    Lighting UnderSky(Lighting lp, float cover, float dark, float fog) {
        auto lum = [](Vector3 c) { return 0.2126f * c.x + 0.7152f * c.y + 0.0722f * c.z; };
        auto grey = [&](Vector3 c, float t, float k) { float l = lum(c); return Vector3{ (c.x + (l - c.x) * t) * k, (c.y + (l - c.y) * t) * k, (c.z + (l - c.z) * t) * k }; };
        bool presetCloudy = lp.clouds > 1.2f;   // the overcast and storm presets are already lit that way
        float ov = presetCloudy ? 0.0f : std::clamp((cover - 0.55f) / 0.4f, 0.0f, 1.0f) * (0.55f + 0.45f * dark);
        float diffuse = lum(lp.keyColor) * 0.05f * ov * (1 - dark);   // sunlight scattered down through the cloud deck
        lp.keyColor = Vector3Scale(lp.keyColor, 1 - 0.9f * ov);
        lp.keyTan += (0.35f - lp.keyTan) * ov;
        float dim = presetCloudy ? 1.0f : 1 - 0.65f * dark * std::min(1.0f, cover * 1.4f);
        lp.ambTop = Vector3AddValue(grey(lp.ambTop, ov * 0.85f, dim), diffuse);
        lp.ambBottom = grey(lp.ambBottom, ov * 0.5f, dim);
        lp.skyZenith = Vector3AddValue(grey(lp.skyZenith, ov * 0.95f, dim), diffuse * 0.6f);
        lp.skyHorizon = Vector3AddValue(grey(lp.skyHorizon, ov * 0.92f, dim), diffuse * 0.6f);
        lp.fogColor = grey(lp.fogColor, std::max(ov, fog) * 0.9f, dim);
        lp.fogDensity = lp.fogDensity * (1 + 2.5f * cover * dark) + fog * 0.012f;   // dense fog: ~250 m visibility
        lp.exposure *= 1 + 1.3f * ov * (0.5f + dark);
        lp.discGain *= 1 - ov;
        lp.stars *= 1 - std::min(1.0f, cover * 1.3f);
        lp.scatter *= 1 + fog * 2.0f + 0.5f * cover * dark;
        return lp;
    }

    RenderTexture2D MakeTarget(int w, int h, bool depth, int format) {
        RenderTexture2D t{};
        t.id = rlLoadFramebuffer();
        rlEnableFramebuffer(t.id);
        t.texture.id = rlLoadTexture(nullptr, w, h, format, 1);
        t.texture.width = w; t.texture.height = h; t.texture.format = format; t.texture.mipmaps = 1;
        rlFramebufferAttach(t.id, t.texture.id, RL_ATTACHMENT_COLOR_CHANNEL0, RL_ATTACHMENT_TEXTURE2D, 0);
        if (depth) {
            t.depth.id = rlLoadTextureDepth(w, h, false);
            t.depth.width = w; t.depth.height = h; t.depth.format = 19; t.depth.mipmaps = 1;
            rlFramebufferAttach(t.id, t.depth.id, RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_TEXTURE2D, 0);
        }
        rlFramebufferComplete(t.id);
        rlDisableFramebuffer();
        SetTextureFilter(t.texture, TEXTURE_FILTER_BILINEAR);
        SetTextureWrap(t.texture, TEXTURE_WRAP_CLAMP);
        return t;
    }
    void Blit(Texture2D src, int w, int h) {   // full-target quad; render textures are stored upside down
        DrawTexturePro(src, { 0, 0, (float)src.width, -(float)src.height }, { 0, 0, (float)w, (float)h }, { 0, 0 }, 0, WHITE);
    }

    Vector3 R(float x, float y, float z) { return { x, y, -z }; }     // world -> render (z mirror)
    Matrix Mirror() { return MatrixScale(1, 1, -1); }
    Color Mix(Color a, Color b, float t) {
        t = std::clamp(t, 0.0f, 1.0f);
        return { (unsigned char)(a.r + (b.r - a.r) * t), (unsigned char)(a.g + (b.g - a.g) * t), (unsigned char)(a.b + (b.b - a.b) * t), (unsigned char)(a.a + (b.a - a.a) * t) };
    }
    std::mt19937 vrng(7);
    float VR(float a, float b) { return std::uniform_real_distribution<float>(a, b)(vrng); }
    float Lin(unsigned char c) { return std::pow(c / 255.0f, 2.2f); }
    float Hash01(uint32_t s, int k) { uint32_t h = s * 2654435761u ^ (uint32_t)(k + 1) * 2246822519u; h ^= h >> 15; h *= 2246822519u; h ^= h >> 13; return (h & 0xFFFF) / 65535.0f; }

    const char* kMatNames[Stage::SurfaceCount + 1] = { "grass", "dirt", "gravel", "water", "stone", "metal", "wood", "sand", "snow", "mud", "tile", "wall" };
    Color SurfaceDust(Surface s) {
        switch (s) {
        case Surface::Grass: return { 90, 110, 60, 160 }; case Surface::Dirt: return { 110, 90, 70, 170 };
        case Surface::Gravel: return { 130, 125, 115, 170 }; case Surface::Water: return { 200, 220, 255, 200 };
        case Surface::Sand: return { 200, 180, 140, 170 }; case Surface::Snow: return { 240, 245, 255, 200 };
        case Surface::Mud: return { 70, 55, 40, 190 }; case Surface::Wood: return { 140, 110, 80, 120 };
        default: return { 150, 145, 140, 120 };
        }
    }
    // colour of blood that has soaked into a material
    Color SoakedBlood(Surface s) {
        switch (s) {
        case Surface::Snow: return { 200, 16, 30, 255 };    // vivid crimson, melted into the snow
        case Surface::Sand: return { 140, 26, 18, 255 };    case Surface::Dirt: return { 110, 20, 14, 255 };
        case Surface::Gravel: return { 125, 18, 14, 255 };  case Surface::Grass: return { 115, 22, 12, 255 };
        case Surface::Mud: return { 80, 16, 10, 255 };      case Surface::Wood: return { 135, 18, 14, 255 };
        default: return { 145, 14, 12, 255 };
        }
    }
}

// ------------------------------------------------------------------------------------------ loading
bool View::Load(const std::string& dir, void (*progress)(float, const char*)) {
    font = LoadFontEx("C:/Windows/Fonts/segoeuib.ttf", 96, nullptr, 0);
    fontLoaded = font.texture.id != 0;
    if (fontLoaded) SetTextureFilter(font.texture, TEXTURE_FILTER_BILINEAR);
    else font = GetFontDefault();

    std::string litFs = kLitFS;
    litFs.replace(litFs.find("//@CLOUDS"), 9, kCloudFns);
    lit = LoadShaderFromMemory(kLitVS, litFs.c_str());
    litBatch = LoadShaderFromMemory(kBatchVS, litFs.c_str());
    lit.locs[SHADER_LOC_MATRIX_MODEL] = GetShaderLocation(lit, "matModel");
    lit.locs[SHADER_LOC_MATRIX_NORMAL] = GetShaderLocation(lit, "matNormal");
    lit.locs[SHADER_LOC_MAP_ALBEDO] = GetShaderLocation(lit, "texture0");
    lit.locs[SHADER_LOC_MAP_NORMAL] = GetShaderLocation(lit, "texture2");
    lit.locs[SHADER_LOC_MAP_ROUGHNESS] = GetShaderLocation(lit, "texture3");
    lit.locs[SHADER_LOC_VERTEX_TANGENT] = GetShaderLocationAttrib(lit, "vertexTangent");
    lit.locs[SHADER_LOC_VECTOR_VIEW] = GetShaderLocation(lit, "viewPos");
    locView = GetShaderLocation(lit, "viewPos"); locViewB = GetShaderLocation(litBatch, "viewPos");
    locLightVP = GetShaderLocation(lit, "lightVP"); locLightVPB = GetShaderLocation(litBatch, "lightVP");
    locShadow = GetShaderLocation(lit, "shadowMap"); locShadowB = GetShaderLocation(litBatch, "shadowMap");
    locTorch = GetShaderLocation(lit, "torchPos"); locTorchB = GetShaderLocation(litBatch, "torchPos");
    locTorchCol = GetShaderLocation(lit, "torchCol"); locTorchColB = GetShaderLocation(litBatch, "torchCol");
    locMoonDir = GetShaderLocation(lit, "moonDir"); locMoonDirB = GetShaderLocation(litBatch, "moonDir");
    locFlash = GetShaderLocation(lit, "flash"); locFlashB = GetShaderLocation(litBatch, "flash");
    locUseMaps = GetShaderLocation(lit, "useMaps"); locUv = GetShaderLocation(lit, "uvScale");
    skin = LoadShaderFromMemory(kSkinVS, litFs.c_str());
    skin.locs[SHADER_LOC_MATRIX_MODEL] = GetShaderLocation(skin, "matModel");
    skin.locs[SHADER_LOC_MAP_ALBEDO] = GetShaderLocation(skin, "texture0");
    oceanShader = LoadShaderFromMemory(kOceanVS, litFs.c_str());
    oceanShader.locs[SHADER_LOC_MATRIX_MODEL] = GetShaderLocation(oceanShader, "matModel");
    for (int k = 0; k < 4; k++) {
        Shader& sh = ShaderK(k);
        RtLocs& L = rl[k];
        L.rtOn = GetShaderLocation(sh, "rtOn"); L.capCount = GetShaderLocation(sh, "capCount");
        L.capA = GetShaderLocation(sh, "capA"); L.capB = GetShaderLocation(sh, "capB"); L.capCol = GetShaderLocation(sh, "capCol");
        L.bound = GetShaderLocation(sh, "groupBound"); L.groupEnd = GetShaderLocation(sh, "groupEnd");
        L.surfaceMode = GetShaderLocation(sh, "surfaceMode"); L.wetness = GetShaderLocation(sh, "wetness");
        L.porosity = GetShaderLocation(sh, "porosity"); L.puddles = GetShaderLocation(sh, "puddles");
        L.snowCover = GetShaderLocation(sh, "snowCover"); L.rain = GetShaderLocation(sh, "rain"); L.time = GetShaderLocation(sh, "time");
        L.waterRect = GetShaderLocation(sh, "waterRect"); L.waterTexel = GetShaderLocation(sh, "waterTexel");
        L.wallTex = GetShaderLocation(sh, "wallTex"); L.waterTex = GetShaderLocation(sh, "waterTex");
        L.roughness = GetShaderLocation(sh, "roughness");
        L.keyColor = GetShaderLocation(sh, "keyColor"); L.keyTan = GetShaderLocation(sh, "keyTan");
        L.ambTop = GetShaderLocation(sh, "ambTop"); L.ambBottom = GetShaderLocation(sh, "ambBottom");
        L.fogColor = GetShaderLocation(sh, "fogColor"); L.fogDensity = GetShaderLocation(sh, "fogDensity");
        L.skyZenith = GetShaderLocation(sh, "skyZenith"); L.skyHorizon = GetShaderLocation(sh, "skyHorizon");
    }
    std::string head = "#version 330\n";
    skyShader = LoadShaderFromMemory(nullptr, (head + kNoise + kSkyFS).c_str());
    cloudShader = LoadShaderFromMemory(nullptr, (head + kCloudFns + kCloudFS).c_str());
    downShader = LoadShaderFromMemory(nullptr, (head + kDownFS).c_str());
    upShader = LoadShaderFromMemory(nullptr, (head + kUpFS).c_str());
    compositeShader = LoadShaderFromMemory(nullptr, (head + kCompositeFS).c_str());
    fxaaShader = LoadShaderFromMemory(nullptr, (head + kFxaaFS).c_str());
    glowShader = LoadShaderFromMemory(nullptr, (head + kGlowFS).c_str());
    for (Shader* sh : { &lit, &litBatch, &skin, &oceanShader }) {
        float zero = 0, rough = 0.6f, sheen = 0.6f; Vector2 one{ 1, 1 }, z2{ 0, 0 };
        int dbg = 0; char* dv = nullptr; size_t dl = 0; if (_dupenv_s(&dv, &dl, "IC_DEBUGVIEW") == 0 && dv) { dbg = atoi(dv); free(dv); }
        SetShaderValue(*sh, GetShaderLocation(*sh, "debugMode"), &dbg, SHADER_UNIFORM_INT);
        SetShaderValue(*sh, GetShaderLocation(*sh, "useMaps"), &zero, SHADER_UNIFORM_FLOAT);
        SetShaderValue(*sh, GetShaderLocation(*sh, "roughness"), &rough, SHADER_UNIFORM_FLOAT);
        SetShaderValue(*sh, GetShaderLocation(*sh, "sheen"), &sheen, SHADER_UNIFORM_FLOAT);
        SetShaderValue(*sh, GetShaderLocation(*sh, "uvScale"), &one, SHADER_UNIFORM_VEC2);
        SetShaderValue(*sh, GetShaderLocation(*sh, "uvOffset"), &z2, SHADER_UNIFORM_VEC2);
        int mode = 0; SetShaderValue(*sh, GetShaderLocation(*sh, "surfaceMode"), &mode, SHADER_UNIFORM_INT);
    }

    // scanned 4K materials (Poly Haven, CC0): decode all JPGs in parallel, upload on this thread
    const int count = (Stage::SurfaceCount + 1) * 3;
    const char* kMaps[3] = { "diff.jpg", "nor_dx.jpg", "arm.jpg" };
    std::vector<Image> images(count);
    std::atomic<int> next{ 0 }, done{ 0 };
    std::vector<std::thread> workers;
    int nThreads = std::max(2, (int)std::thread::hardware_concurrency() - 2);
    for (int t = 0; t < nThreads; t++)
        workers.emplace_back([&] {
            for (int k; (k = next++) < count;) {
                images[k] = LoadImage((dir + "/textures/" + kMatNames[k / 3] + "/" + kMaps[k % 3]).c_str());
                done++;
            }
        });
    while (done < count) {
        if (progress) progress(0.9f * done / count, kMatNames[std::min(count - 1, (int)done) / 3]);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    for (auto& w : workers) w.join();
    for (int i = 0; i <= Stage::SurfaceCount; i++) {
        if (progress) progress(0.9f + 0.1f * i / (Stage::SurfaceCount + 1), kMatNames[i]);
        Mat& m = mats[i];
        Texture2D* tex[3] = { &m.diff, &m.nor, &m.arm };
        for (int k = 0; k < 3; k++) {
            Image& img = images[i * 3 + k];
            if (!img.data) continue;
            *tex[k] = LoadTextureFromImage(img);
            UnloadImage(img);
            GenTextureMipmaps(tex[k]);
            SetTextureFilter(*tex[k], TEXTURE_FILTER_ANISOTROPIC_16X);
            SetTextureWrap(*tex[k], TEXTURE_WRAP_REPEAT);
        }
        m.ok = m.diff.id && m.nor.id && m.arm.id;
    }
    const char* names[2] = { "kaito", "vex" };
    for (int i = 0; i < 2; i++) LoadModel(models[i], dir + "/fighters/" + names[i]);
    plane = GenMeshPlane(1, 1, 1, 1); GenMeshTangents(&plane);
    {   // ground tile: 1 m across x (scaled per zone), the ground field's full depth in z, a vertex every 4 cm
        const int rx = 26, rz = (int)std::lround((GroundSim::Z1 - GroundSim::Z0) / 0.04f) + 1;
        Mesh& g = groundTile;
        g.vertexCount = rx * rz; g.triangleCount = (rx - 1) * (rz - 1) * 2;
        g.vertices = (float*)MemAlloc(g.vertexCount * 3 * sizeof(float));
        g.normals = (float*)MemAlloc(g.vertexCount * 3 * sizeof(float));
        g.texcoords = (float*)MemAlloc(g.vertexCount * 2 * sizeof(float));
        g.indices = (unsigned short*)MemAlloc(g.triangleCount * 3 * sizeof(unsigned short));
        for (int k = 0; k < rz; k++)
            for (int i = 0; i < rx; i++) {
                int v = k * rx + i;
                g.vertices[v * 3] = i / (float)(rx - 1) - 0.5f; g.vertices[v * 3 + 1] = 0;
                g.vertices[v * 3 + 2] = GroundSim::Z0 + (GroundSim::Z1 - GroundSim::Z0) * k / (float)(rz - 1);
                g.normals[v * 3] = 0; g.normals[v * 3 + 1] = 1; g.normals[v * 3 + 2] = 0;
                g.texcoords[v * 2] = i / (float)(rx - 1); g.texcoords[v * 2 + 1] = k / (float)(rz - 1);
            }
        int t = 0;
        for (int face = 0; face < (rx - 1) * (rz - 1); face++) {   // same winding as GenMeshPlane
            int i = face + face / (rx - 1);
            g.indices[t++] = (unsigned short)(i + rx); g.indices[t++] = (unsigned short)(i + 1); g.indices[t++] = (unsigned short)i;
            g.indices[t++] = (unsigned short)(i + rx); g.indices[t++] = (unsigned short)(i + rx + 1); g.indices[t++] = (unsigned short)(i + 1);
        }
        GenMeshTangents(&g);
        UploadMesh(&g, false);
    }
    cube = GenMeshCube(1, 1, 1); GenMeshTangents(&cube);
    sphere = GenMeshSphere(1, 14, 20);
    cyl = GenMeshCylinder(1, 1, 18);
    material = LoadMaterialDefault();
    material.shader = lit;

    // shadow map (used only with ray tracing off): depth-only framebuffer, 4096 x 4096
    shadow.id = rlLoadFramebuffer();
    shadow.texture.width = shadow.texture.height = 4096;
    shadow.depth.id = rlLoadTextureDepth(4096, 4096, false);
    shadow.depth.width = shadow.depth.height = 4096; shadow.depth.format = 19; shadow.depth.mipmaps = 1;
    rlEnableFramebuffer(shadow.id);
    rlFramebufferAttach(shadow.id, shadow.depth.id, RL_ATTACHMENT_DEPTH, RL_ATTACHMENT_TEXTURE2D, 0);
    bool fbOk = rlFramebufferComplete(shadow.id);
    rlDisableFramebuffer();
    LoadStageAssets(dir, progress);
    if (progress) progress(1, "done");
    return fbOk;
}

bool View::LoadModel(SkinnedModel& m, const std::string& dir) {
    FILE* f = nullptr;
    if (fopen_s(&f, (dir + "/model.icfm").c_str(), "rb") != 0 || !f) return false;
    char magic[4]; int version = 0, count = 0; unsigned char col[6];
    bool ok = fread(magic, 1, 4, f) == 4 && memcmp(magic, "ICFM", 4) == 0 && fread(&version, 4, 1, f) == 1 && fread(&count, 4, 1, f) == 1 && fread(col, 1, 6, f) == 6;
    m.cloth = { col[0], col[1], col[2], 255 }; m.wraps = { col[3], col[4], col[5], 255 };
    for (int s = 0; ok && s < count; s++) {
        char name[32], tex[64]; int mode = 0, nv = 0, ni = 0;
        ok = fread(name, 1, 32, f) == 32 && fread(tex, 1, 64, f) == 64 && fread(&mode, 4, 1, f) == 1 && fread(&nv, 4, 1, f) == 1 && fread(&ni, 4, 1, f) == 1;
        if (!ok || nv <= 0 || ni <= 0) break;
        std::vector<float> pos(nv * 3), nrm(nv * 3), uv(nv * 2), ids(nv * 4), ws(nv * 4);
        std::vector<unsigned char> clr(nv * 4); std::vector<unsigned int> idx(ni);
        ok = fread(pos.data(), 4, pos.size(), f) == pos.size() && fread(nrm.data(), 4, nrm.size(), f) == nrm.size() && fread(uv.data(), 4, uv.size(), f) == uv.size()
          && fread(clr.data(), 1, clr.size(), f) == clr.size() && fread(ids.data(), 4, ids.size(), f) == ids.size() && fread(ws.data(), 4, ws.size(), f) == ws.size()
          && fread(idx.data(), 4, idx.size(), f) == idx.size();
        if (!ok) break;
        // raylib meshes index with 16 bits: expand to plain triangles
        SkinnedModel::Sub sub;
        Mesh& me = sub.mesh;
        me.vertexCount = ni; me.triangleCount = ni / 3;
        me.vertices = (float*)RL_MALLOC(ni * 3 * sizeof(float)); me.normals = (float*)RL_MALLOC(ni * 3 * sizeof(float));
        me.texcoords = (float*)RL_MALLOC(ni * 2 * sizeof(float)); me.colors = (unsigned char*)RL_MALLOC(ni * 4);
        std::vector<float> eids(ni * 4), ews(ni * 4);
        for (int k = 0; k < ni; k++) {
            unsigned int v = idx[k];
            memcpy(me.vertices + k * 3, &pos[v * 3], 12); memcpy(me.normals + k * 3, &nrm[v * 3], 12);
            memcpy(me.texcoords + k * 2, &uv[v * 2], 8); memcpy(me.colors + k * 4, &clr[v * 4], 4);
            memcpy(&eids[k * 4], &ids[v * 4], 16); memcpy(&ews[k * 4], &ws[v * 4], 16);
        }
        UploadMesh(&me, false);
        rlEnableVertexArray(me.vaoId);
        sub.vboIds = rlLoadVertexBuffer(eids.data(), (int)(eids.size() * sizeof(float)), false);
        rlSetVertexAttribute(8, 4, RL_FLOAT, false, 0, 0); rlEnableVertexAttribute(8);
        sub.vboWeights = rlLoadVertexBuffer(ews.data(), (int)(ews.size() * sizeof(float)), false);
        rlSetVertexAttribute(9, 4, RL_FLOAT, false, 0, 0); rlEnableVertexAttribute(9);
        rlDisableVertexArray();
        sub.mode = mode;
        if (tex[0]) {
            sub.tex = LoadTexture((dir + "/" + std::string(tex, strnlen(tex, 64))).c_str());
            if (sub.tex.id) { GenTextureMipmaps(&sub.tex); SetTextureFilter(sub.tex, TEXTURE_FILTER_ANISOTROPIC_16X); }
        }
        if (!sub.tex.id) sub.tex = { rlGetTextureIdDefault(), 1, 1, 1, 7 };
        m.subs.push_back(sub);
    }
    fclose(f);
    m.ok = ok && !m.subs.empty();
    return m.ok;
}

void View::DrawSkinned(const FightFx& fx, int p, bool casters) {
    SkinnedModel& m = models[p];
    BonePose b[FightFx::BoneCount];
    fx.RagdollPose(p, b);
    for (int i = 0; i < FightFx::BoneCount; i++) {   // rest pose -> current physics pose, per ragdoll body
        Vec3f c; int face = 1;
        fx.PartBind(p, i, c, face);
        Matrix S = MatrixMultiply(MatrixMultiply(MatrixMultiply(MatrixTranslate(-c.x, -c.y, -c.z), MatrixScale((float)face, 1, 1)),
                                  QuaternionToMatrix({ b[i].rot[0], b[i].rot[1], b[i].rot[2], b[i].rot[3] })), MatrixTranslate(b[i].pos.x, b[i].pos.y, b[i].pos.z));
        SetShaderValueMatrix(skin, GetShaderLocation(skin, TextFormat("parts[%i]", i)), S);
    }
    const DamageModel& dm = fx.damage[p];
    float soaked = fx.weather.soaked[p];
    auto lin = [&](Color c, float dark) { return Vector3{ Lin(c.r) * (1 - dark), Lin(c.g) * (1 - dark), Lin(c.b) * (1 - dark) }; };
    Vector3 cloth = lin(m.cloth, soaked * 0.35f), wraps = lin(m.wraps, soaked * 0.25f);
    Vector4 blood{ dm.bloodCover[0], dm.bloodCover[1], dm.bloodCover[2], dm.bloodCover[3] };
    Vector4 bruise{ std::min(1.0f, dm.bruise[0] + dm.swelling[0] * 0.5f), dm.bruise[1], dm.bruise[2], dm.bruise[3] };
    float pale = dm.internalBleed;
    SetShaderValue(skin, GetShaderLocation(skin, "clothCol"), &cloth, SHADER_UNIFORM_VEC3);
    SetShaderValue(skin, GetShaderLocation(skin, "wrapCol"), &wraps, SHADER_UNIFORM_VEC3);
    SetShaderValue(skin, GetShaderLocation(skin, "bloodCover4"), &blood, SHADER_UNIFORM_VEC4);
    SetShaderValue(skin, GetShaderLocation(skin, "bruise4"), &bruise, SHADER_UNIFORM_VEC4);
    SetShaderValue(skin, GetShaderLocation(skin, "pale"), &pale, SHADER_UNIFORM_FLOAT);
    Vector4 mud{ dm.mud[0], dm.mud[1], dm.mud[2], dm.mud[3] }, sand{ dm.sand[0], dm.sand[1], dm.sand[2], dm.sand[3] }, snow{ dm.snow[0], dm.snow[1], dm.snow[2], dm.snow[3] };
    SetShaderValue(skin, GetShaderLocation(skin, "mud4"), &mud, SHADER_UNIFORM_VEC4);
    SetShaderValue(skin, GetShaderLocation(skin, "sand4"), &sand, SHADER_UNIFORM_VEC4);
    SetShaderValue(skin, GetShaderLocation(skin, "snow4"), &snow, SHADER_UNIFORM_VEC4);
    if (!casters) SetupLights(2);
    SetShaderValue(skin, GetShaderLocation(skin, "selfGroup"), &p, SHADER_UNIFORM_INT);
    Shader keep = material.shader;
    material.shader = skin;
    material.maps[MATERIAL_MAP_ALBEDO].color = WHITE;
    bool cut = fx.Decapitated(p);
    const float neckCut = 1.50f;   // rest-pose height of the cut: through the neck just under the jaw
    int locSide = GetShaderLocation(skin, "cutSide"), locPart = GetShaderLocation(skin, "cutPart"), locY = GetShaderLocation(skin, "cutY");
    int head = FightFx::Head;
    SetShaderValue(skin, locPart, &head, SHADER_UNIFORM_INT);
    SetShaderValue(skin, locY, &neckCut, SHADER_UNIFORM_FLOAT);
    if (cut) { rlDrawRenderBatchActive(); glEnable(0x3000 /*GL_CLIP_DISTANCE0*/); }
    for (int side = cut ? 1 : 0; side <= (cut ? 2 : 0); side++) {
        SetShaderValue(skin, locSide, &side, SHADER_UNIFORM_INT);
        for (auto& s : m.subs) {
            SetSurface(s.mode, 0, 0, 2);
            material.maps[MATERIAL_MAP_ALBEDO].texture = s.tex;
            DrawMesh(s.mesh, material, Mirror());
        }
    }
    int whole = 0;
    SetShaderValue(skin, locSide, &whole, SHADER_UNIFORM_INT);
    if (cut) { rlDrawRenderBatchActive(); glDisable(0x3000); }
    material.shader = keep;
    material.maps[MATERIAL_MAP_ALBEDO].texture = { rlGetTextureIdDefault(), 1, 1, 1, 7 };
    if (cut) {
        // the cut ends: raw muscle around the white of the cervical vertebra, the dark opening of the windpipe in front
        // (the spine sits toward the back of the neck); on the body following the chest, on the head following the head
        for (int end = 0; end < 2; end++) {
            int bone = end ? FightFx::Head : FightFx::Chest;
            Vec3f c; int face = 1; fx.PartBind(p, bone, c, face);
            Matrix S = MatrixMultiply(MatrixMultiply(MatrixMultiply(MatrixTranslate(-c.x, -c.y, -c.z), MatrixScale((float)face, 1, 1)),
                                      QuaternionToMatrix({ b[bone].rot[0], b[bone].rot[1], b[bone].rot[2], b[bone].rot[3] })), MatrixTranslate(b[bone].pos.x, b[bone].pos.y, b[bone].pos.z));
            float y = neckCut - (end ? 0.0f : 0.004f), t = 0.008f;
            auto disc = [&](float x, float z, float rx, float rz, float lift, Color col) {
                Matrix local = MatrixMultiply(MatrixScale(rx, t, rz), MatrixTranslate(x, y - t * 0.5f + lift * (end ? -1.0f : 1.0f), z));
                DrawPart(cyl, MatrixMultiply(local, S), col);
            };
            disc(-0.015f, 0, 0.056f, 0.05f, 0, { 120, 18, 16, 255 });          // muscle
            disc(-0.04f, 0, 0.014f, 0.016f, 0.002f, { 226, 214, 196, 255 });   // vertebra, toward the back
            disc(0.025f, 0, 0.009f, 0.009f, 0.002f, { 34, 8, 8, 255 });         // windpipe opening, toward the front
        }
    }
    // footwear: a shoe over each foot, carried by the shin (the foot rides on it), placed from the foot's rest position
    int wear = footwear[p];
    if (wear > 0) {
        struct Look { Color upper, sole; float rough, h; } looks[] = {
            {}, { { 228, 228, 232, 255 }, { 245, 245, 245, 255 }, 0.7f, 0.085f },   // sneakers: white canvas and rubber
            { { 52, 30, 20, 255 }, { 30, 22, 18, 255 }, 0.3f, 0.075f },             // leather shoes: dark brown, polished
            { { 92, 60, 36, 255 }, { 28, 24, 22, 255 }, 0.55f, 0.09f },             // boots: tan leather
            { { 18, 16, 18, 255 }, { 22, 20, 20, 255 }, 0.25f, 0.06f },             // high heels: black patent
            { { 120, 116, 128, 255 }, { 90, 86, 84, 255 }, 0.9f, 0.07f } };         // slippers: grey felt
        const Look& lk = looks[std::clamp(wear, 1, 5)];
        if (!casters) SetShaderValue(lit, rl[0].roughness, &lk.rough, SHADER_UNIFORM_FLOAT);
        for (int side = 0; side < 2; side++) {
            int bone = side ? FightFx::ShinR : FightFx::ShinL;
            Vec3f c; int face = 1; fx.PartBind(p, bone, c, face);
            Matrix S = MatrixMultiply(MatrixMultiply(MatrixMultiply(MatrixTranslate(-c.x, -c.y, -c.z), MatrixScale((float)face, 1, 1)),
                                      QuaternionToMatrix({ b[bone].rot[0], b[bone].rot[1], b[bone].rot[2], b[bone].rot[3] })), MatrixTranslate(b[bone].pos.x, b[bone].pos.y, b[bone].pos.z));
            float z = side ? -0.085f : 0.086f, lift = wear == 4 ? 0.07f : 0.0f;   // heels raise the heel of the foot
            // rounded shapes: an ellipsoid upper wrapped round the foot, a flattened ellipsoid sole (round toe and heel)
            auto blob = [&](Mesh& mesh, float x, float y, float zz, float rx, float ry, float rz, float pitch, Color col) {
                Matrix local = MatrixMultiply(MatrixMultiply(MatrixScale(rx, ry, rz), MatrixRotateZ(pitch)), MatrixTranslate(x, y, zz));
                DrawPart(mesh, MatrixMultiply(local, S), col);
            };
            float pitch = wear == 4 ? -0.3f : 0.0f;
            blob(sphere, 0.058f, lk.h * 0.42f + lift * 0.5f, z, 0.145f, lk.h * 0.6f, 0.056f, pitch, lk.upper);   // the upper (past the toes)
            blob(sphere, 0.052f, 0.012f + lift * 0.5f, z, 0.14f, 0.015f, 0.057f, pitch, lk.sole);              // the sole
            if (wear == 1) blob(sphere, 0.15f, 0.03f, z, 0.045f, 0.028f, 0.05f, 0, lk.sole);                   // a sneaker's rubber toe cap
            if (wear == 3) DrawPart(cyl, MatrixMultiply(MatrixMultiply(MatrixScale(0.058f, 0.21f, 0.058f), MatrixTranslate(-0.012f, 0.06f, z)), S), lk.upper);   // boot shaft up the shin
            if (wear == 4) DrawPart(cyl, MatrixMultiply(MatrixMultiply(MatrixScale(0.011f, 0.075f, 0.011f), MatrixTranslate(-0.072f, 0.0f, z)), S), lk.sole);   // the heel
        }
        if (!casters) { float def = 0.6f; SetShaderValue(lit, rl[0].roughness, &def, SHADER_UNIFORM_FLOAT); }
    }
}

Shader& View::ShaderK(int k) { return k == 0 ? lit : k == 1 ? litBatch : k == 2 ? skin : oceanShader; }

bool View::ShadersOk() const {
    for (const Shader* s : { &lit, &litBatch, &skin, &oceanShader, &cloudShader, &skyShader, &downShader, &upShader, &compositeShader, &fxaaShader, &glowShader })
        if (!s->id || s->id == rlGetShaderIdDefault()) return false;
    return true;
}
Vector3 View::KeyFrom() const {
    const Lighting& lp = kLighting[std::clamp(lighting, 0, kLightingCount - 1)];
    Vector3 k = lp.keyFrom;
    if (std::string(lp.name) == "sunrise") {   // the sun climbs out of the sea: about 4 to 18 degrees over seven minutes
        float rise = std::min(1.0f, stageTime / 420.0f);
        k.y = std::tan((4.0f + 14.0f * rise) * DEG2RAD);
    }
    return Vector3Normalize(k);
}

int View::LightingCount() { return kLightingCount; }
const char* View::LightingName(int i) { return kLighting[std::clamp(i, 0, kLightingCount - 1)].name; }

void View::ReleaseTargets() {
    if (hdr.id) UnloadRenderTexture(hdr);
    if (ldr.id) UnloadRenderTexture(ldr);
    for (auto& b : bloom) if (b.id) UnloadRenderTexture(b);
    hdr = ldr = {}; for (auto& b : bloom) b = {};
    targetW = targetH = 0;
}

void View::EnsureTargets(int w, int h) {
    if (w == targetW && h == targetH && hdr.id) return;
    ReleaseTargets();
    hdr = MakeTarget(w, h, true, PIXELFORMAT_UNCOMPRESSED_R16G16B16A16);
    ldr = MakeTarget(w, h, false, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
    int bw = w, bh = h;
    for (auto& b : bloom) { bw = std::max(1, bw / 2); bh = std::max(1, bh / 2); b = MakeTarget(bw, bh, false, PIXELFORMAT_UNCOMPRESSED_R16G16B16A16); }
    targetW = w; targetH = h;
}

void View::Unload() {
    for (Mat& m : mats) { UnloadTexture(m.diff); UnloadTexture(m.nor); UnloadTexture(m.arm); }
    if (waterTex.id) UnloadTexture(waterTex);
    ReleaseTargets();
    for (Shader* s : { &skyShader, &downShader, &upShader, &compositeShader, &fxaaShader, &glowShader }) UnloadShader(*s);
    UnloadShader(lit); UnloadShader(litBatch);
    if (fontLoaded) UnloadFont(font);
    rlUnloadFramebuffer(shadow.id);
}

// ------------------------------------------------------------------------------------------ effects
void View::OnFootfall(float x, float strength, Surface s) {
    if (s == Surface::Water) return;   // spray in the stream is simulated (FightFx::water)
    int n = (int)(4 + strength * 10);
    if (s == Surface::Stone || s == Surface::Metal || s == Surface::Tile || s == Surface::Wood) n /= 3;
    if (wetness > 0.5f && (s == Surface::Dirt || s == Surface::Sand || s == Surface::Gravel)) n /= 3;   // wet ground doesn't raise dust
    Color c = SurfaceDust(s);
    for (int i = 0; i < n; i++) {
        float spread = 0.15f + strength * 0.1f;
        parts.push_back({ R(x + VR(-spread, spread), 0.02f, VR(-0.2f, 0.2f)),
                          { VR(-0.8f, 0.8f) * strength, VR(0.3f, 0.9f) * (0.5f + strength * 0.5f), VR(-0.5f, 0.5f) },
                          0, VR(0.4f, 0.9f), VR(0.02f, 0.06f), c, 0.6f });
    }
}

void View::OnHit(float x, float y, bool heavy, bool blocked, int facing) {
    shake = std::max(shake, heavy ? 0.12f : 0.05f);
    flash = std::max(flash, heavy ? 0.35f : 0.15f);
    int n = blocked ? 10 : (heavy ? 22 : 12);
    Color c = blocked ? Color{ 180, 210, 255, 255 } : Color{ 255, 240, 210, 255 };
    for (int i = 0; i < n; i++)
        parts.push_back({ R(x, y, VR(-0.08f, 0.08f)), { facing * VR(0.5f, 4.5f), VR(-1.5f, 2.5f), -VR(-1.5f, 1.5f) }, 0, VR(0.08f, 0.22f), VR(0.006f, 0.016f), c, 2.0f });
}

void View::OnKO() { shake = 0.3f; flash = 0.6f; }

void View::Announce(const std::string& text, float seconds, Color c, const std::string& sub) {
    annText = text; annSub = sub; annTime = 0; annMax = seconds; annColor = c;
}
void View::ShowCombo(int p, int hits) { if (hits >= 2) { comboHits[p] = hits; comboTime[p] = 1.6f; } }
void View::ShowInjury(int p, const std::string& t) { injuryText[p] = t; injuryTime[p] = 3.0f; }
void View::ResetHud() { comboHits[0] = comboHits[1] = 0; injuryTime[0] = injuryTime[1] = 0; shownHealth[0] = shownHealth[1] = 1; }

void View::Update(const MatchState& s, float dt, bool demo) {
    time += dt;
    UpdateStage(dt);
    // camera: centred on the fighters, pulls back as they separate
    float mid = (s.p[0].x + s.p[1].x) * 0.0005f;
    float sep = std::fabs(s.p[0].x - s.p[1].x) * 0.001f;
    float target = std::clamp(mid, -5.0f, 5.0f);   // the tighter view follows a fighter right up to the walls (+-6.8 m)
    cameraX += (target - cameraX) * std::min(1.0f, dt * 4.0f);
    // close framing like Tekken / Mortal Kombat: a 32 degree lens about 4 m back at hip height, so a fighter fills
    // about three quarters of the screen height (feet near the bottom, headroom above). The camera only pulls back
    // as far as the gap between the fighters needs (both bodies plus a margin across a 16:9 frame), and eases there.
    const float fov = 32, tanH = std::tan(fov * 0.5f * DEG2RAD) * 16.0f / 9.0f;
    float need = (sep + 1.7f) / (2 * tanH);
    float distTarget = std::clamp(need, 4.0f, 6.2f);
    camDist += (distTarget - camDist) * std::min(1.0f, dt * 3.0f);
    float dist = camDist;
    float sx = shake > 0 ? VR(-1, 1) * shake * 0.06f : 0, sy = shake > 0 ? VR(-1, 1) * shake * 0.045f : 0;
    shake = std::max(0.0f, shake - dt);
    flash = std::max(0.0f, flash - dt * 2.5f);
    lightning = std::max(0.0f, lightning - dt);
    float lift = (dist - 4.0f) * 0.08f;   // a little higher as it pulls back, so the floor between them stays readable
    cam.position = R(cameraX + sx, 1.18f + lift + sy + (demo ? 0.06f : 0), -dist);
    cam.target = R(cameraX + sx * 0.5f, 0.98f + lift * 0.5f, 0.4f);
    cam.up = { 0, 1, 0 }; cam.fovy = fov; cam.projection = CAMERA_PERSPECTIVE;
    // after a body goes down for good (the dismemberment test): rise and look down over it and the blood spreading round it
    aftermathT += ((aftermath ? 1.0f : 0.0f) - aftermathT) * std::min(1.0f, dt * 1.5f);
    if (aftermathT > 0.01f) {
        cam.position.y += 0.9f * aftermathT; cam.position.z -= 0.6f * aftermathT * (cam.position.z < 0 ? 1 : -1);
        cam.target.y = cam.target.y + (0.25f - cam.target.y) * aftermathT;
    }
    if (closeup >= 0) {   // 0/1 upper body, 2/3 face
        int who = closeup & 1; bool face = closeup >= 2;
        float fxp = s.p[who].x * 0.001f, fc = (float)s.p[who].facing;
        cam.position = face ? R(fxp + fc * 0.55f, 1.68f, -0.32f) : R(fxp + fc * 1.1f, 1.5f, -1.0f);
        cam.target = face ? R(fxp + fc * 0.05f, 1.62f, 0) : R(fxp, 1.35f, 0);
        cam.fovy = face ? 30 : 34;
    }

    for (auto& p : parts) {
        p.life += dt;
        p.v.y -= p.grav * dt;
        if (p.grav < 0) p.v.x += (weather == 1 ? 1.2f : 0.3f) * dt;   // flames lean with the wind
        p.p = Vector3Add(p.p, Vector3Scale(p.v, dt));
        if (p.p.y < 0.005f) { p.p.y = 0.005f; p.v = Vector3Scale(p.v, 0.3f); }
    }
    parts.erase(std::remove_if(parts.begin(), parts.end(), [](const Particle& p) { return p.life >= p.max; }), parts.end());
    // torch flames rise from wherever the brazier bowls are
    for (int t = 0; t < 2; t++)
        for (int k = 0; k < 3; k++)
            parts.push_back({ R(torchWorld[t].x + VR(-0.08f, 0.08f), torchWorld[t].y - 0.17f, torchWorld[t].z + VR(-0.08f, 0.08f)), { VR(-0.1f, 0.1f), VR(0.5f, 1.1f), VR(-0.1f, 0.1f) },
                              0, VR(0.35f, 0.7f), VR(0.03f, 0.07f), { 255, (unsigned char)VR(110, 190), 40, 255 }, -0.6f });
    if (annMax > 0) annTime += dt;
    for (int p = 0; p < 2; p++) { comboTime[p] -= dt; injuryTime[p] -= dt;
        float h = (float)s.p[p].health / Sim::MaxHealth; shownHealth[p] += (h - shownHealth[p]) * std::min(1.0f, dt * (h < shownHealth[p] ? 2.0f : 8.0f)); }
}

// ------------------------------------------------------------------------------------------ ray-traced scene
Color View::FighterColor(const FightFx& fx, int p, int i, const Look& look) const {
    const DamageModel& dm = fx.damage[p];
    float soaked = fx.weather.soaked[p];
    auto damaged = [&](Color c, int region, bool skin) {
        Color blood{ 180, 10, 12, 255 }, bruise{ 92, 58, 92, 255 };
        if (skin) c = Mix(c, bruise, dm.bruise[region] * 0.45f + dm.swelling[region] * 0.2f);
        if (skin && dm.internalBleed > 0) c = Mix(c, { 200, 195, 190, 255 }, dm.internalBleed * 0.3f);   // pale
        if (!skin) c = Mix(c, { 0, 0, 0, 255 }, soaked * 0.35f);                                         // wet cloth goes darker
        return Mix(c, blood, dm.bloodCover[region] * (skin ? 0.55f : 0.4f) * (1 - soaked * 0.4f));       // rain rinses it
    };
    switch (i) {
    case FightFx::Head: return damaged(look.skin, 0, true);
    case FightFx::Chest: case FightFx::Abdomen: case FightFx::UpperArmL: case FightFx::UpperArmR: return damaged(look.gi, 1, false);
    case FightFx::Pelvis: return Mix(look.giDark, { 0, 0, 0, 255 }, soaked * 0.3f);
    case FightFx::ForearmL: case FightFx::ForearmR: return damaged(look.skin, 1, true);
    default: return damaged(look.gi, 2, false);
    }
}

void View::BuildRtScene(const FightFx& fx, const Look looks[2]) {
    capCount = 0;
    auto add = [&](Vector3 a, Vector3 b, float r, Color c, float rough) {   // world-space ends
        if (capCount >= MaxCaps) return;
        Vector3 ra = R(a.x, a.y, a.z), rb = R(b.x, b.y, b.z);
        if (Vector3Distance(ra, rb) < 0.001f) rb.y += 0.001f;
        capA[capCount] = { ra.x, ra.y, ra.z, r }; capB[capCount] = { rb.x, rb.y, rb.z, 0 };
        capCol[capCount] = { Lin(c.r), Lin(c.g), Lin(c.b), rough };
        capCount++;
    };
    for (int p = 0; p < 2; p++) {
        if (fx.RagdollActive(p)) {
            BonePose b[FightFx::BoneCount];
            fx.RagdollPose(p, b);
            for (int i = 0; i < FightFx::BoneCount; i++) {
                Vec3f a, c; float r;
                if (fx.PartCapsule(p, i, a, c, r)) add({ a.x, a.y, a.z }, { c.x, c.y, c.z }, r, FighterColor(fx, p, i, looks[p]), 0.7f);
            }
            for (int i : { (int)FightFx::ForearmL, (int)FightFx::ForearmR, (int)FightFx::ShinL, (int)FightFx::ShinR }) {
                Quaternion q{ b[i].rot[0], b[i].rot[1], b[i].rot[2], b[i].rot[3] };
                Vector3 pos{ b[i].pos.x, b[i].pos.y, b[i].pos.z };
                FightFx::PartDims d = fx.PartShape(p, i);
                if (i == FightFx::ForearmL || i == FightFx::ForearmR) {
                    Vector3 h = Vector3Add(pos, Vector3RotateByQuaternion({ 0, -d.a - 0.02f, 0 }, q));
                    add(h, h, 0.05f, looks[p].hands, 0.7f);
                } else {
                    Vector3 f = Vector3Add(pos, Vector3RotateByQuaternion({ 0.06f, -d.a - d.b + 0.02f, 0 }, q));
                    Vector3 ax = Vector3RotateByQuaternion({ 0.09f, 0, 0 }, q);
                    add(Vector3Subtract(f, ax), Vector3Add(f, ax), 0.04f, looks[p].feet, 0.7f);
                }
            }
        }
        groupEnd[p] = capCount;
    }
    for (int i = 0; i < 2; i++) {
        BonePose bp;
        if (!fx.BrazierPose(i, bp)) continue;
        Quaternion q{ bp.rot[0], bp.rot[1], bp.rot[2], bp.rot[3] };
        Vector3 base{ bp.pos.x, bp.pos.y, bp.pos.z };
        auto at = [&](float x, float y, float z) { return Vector3Add(base, Vector3RotateByQuaternion({ x, y, z }, q)); };
        Color iron{ 40, 36, 34, 255 };
        add(at(0, 0.03f, 0), at(0, 1.0f, 0), 0.03f, iron, 0.45f);
        add(at(-0.15f, 1.09f, 0), at(0.15f, 1.09f, 0), 0.075f, iron, 0.45f);
        add(at(0, 1.09f, -0.15f), at(0, 1.09f, 0.15f), 0.075f, iron, 0.45f);
        torchWorld[i] = at(0, 1.35f, 0);
    }
    groupEnd[2] = capCount;
    // a bounding sphere per group, so most rays skip its capsules
    int start = 0;
    for (int g = 0; g < 3; g++) {
        int end = groupEnd[g];
        if (end == start) { groupBound[g] = { 0, 0, 0, 0 }; start = end; continue; }
        Vector3 c{ 0, 0, 0 };
        for (int i = start; i < end; i++) c = Vector3Add(c, Vector3Scale(Vector3Add({ capA[i].x, capA[i].y, capA[i].z }, { capB[i].x, capB[i].y, capB[i].z }), 0.5f));
        c = Vector3Scale(c, 1.0f / (end - start));
        float r = 0;
        for (int i = start; i < end; i++)
            r = std::max({ r, Vector3Distance(c, { capA[i].x, capA[i].y, capA[i].z }) + capA[i].w, Vector3Distance(c, { capB[i].x, capB[i].y, capB[i].z }) + capA[i].w });
        groupBound[g] = { c.x, c.y, c.z, r };
        start = end;
    }
    wetness = fx.weather.wetness; snowCover = fx.weather.snowCover; rainOn = fx.weather.kind == 1 ? 1.0f : 0.0f;
}

void View::UploadWater(const FightFx& fx) {
    const WaterSim& w = fx.water;
    if (!w.nx) return;
    if (w.nx != waterW || w.nz != waterH || !waterTex.id) {
        if (waterTex.id) UnloadTexture(waterTex);
        waterW = w.nx; waterH = w.nz;
        waterPixels.assign((size_t)waterW * waterH * 4, 0.0f);
        Image img{ waterPixels.data(), waterW, waterH, 1, PIXELFORMAT_UNCOMPRESSED_R32G32B32A32 };
        waterTex = LoadTextureFromImage(img);
        SetTextureFilter(waterTex, TEXTURE_FILTER_BILINEAR);
        SetTextureWrap(waterTex, TEXTURE_WRAP_CLAMP);
    }
    for (size_t i = 0; i < w.eta.size(); i++) {
        waterPixels[i * 4 + 0] = w.eta[i]; waterPixels[i * 4 + 1] = w.dye[i]; waterPixels[i * 4 + 2] = w.bed[i]; waterPixels[i * 4 + 3] = w.wet[i];
    }
    UpdateTexture(waterTex, waterPixels.data());
}

void View::UploadLiquid(const FightFx& fx) {
    const LiquidFilm& f = fx.film;
    if (!f.nx) return;
    if (f.nx != liquidW || f.nz != liquidH || !liquidTex.id) {
        if (liquidTex.id) UnloadTexture(liquidTex);
        liquidW = f.nx; liquidH = f.nz;
        std::vector<float> zero((size_t)liquidW * liquidH * 4, 0.0f);
        Image img{ zero.data(), liquidW, liquidH, 1, PIXELFORMAT_UNCOMPRESSED_R32G32B32A32 };
        liquidTex = LoadTextureFromImage(img);
        SetTextureFilter(liquidTex, TEXTURE_FILTER_BILINEAR);
        SetTextureWrap(liquidTex, TEXTURE_WRAP_CLAMP);
        f.dirtyX0 = f.dirtyZ0 = 0; f.dirtyX1 = f.nx - 1; f.dirtyZ1 = f.nz - 1;
    }
    if (f.dirtyX1 < 0) return;
    int x0 = std::max(0, f.dirtyX0), x1 = std::min(f.nx - 1, f.dirtyX1), z0 = std::max(0, f.dirtyZ0), z1 = std::min(f.nz - 1, f.dirtyZ1);
    int w = x1 - x0 + 1, h = z1 - z0 + 1;
    liquidPixels.resize((size_t)w * h * 4);
    for (int k = 0; k < h; k++)
        for (int i = 0; i < w; i++) {
            size_t s = (size_t)(z0 + k) * f.nx + x0 + i, d = ((size_t)k * w + i) * 4;
            liquidPixels[d] = f.blood[s]; liquidPixels[d + 1] = f.stain[s]; liquidPixels[d + 2] = f.age[s]; liquidPixels[d + 3] = f.crust[s];
        }
    UpdateTextureRec(liquidTex, { (float)x0, (float)z0, (float)w, (float)h }, liquidPixels.data());
    f.ClearDirty();
}

void View::UploadGround(const FightFx& fx) {
    const GroundSim& g = fx.ground;
    if (!g.nx) return;
    if (g.nx != groundW || g.nz != groundH || !groundTex.id) {
        if (groundTex.id) UnloadTexture(groundTex);
        groundW = g.nx; groundH = g.nz;
        std::vector<float> zero((size_t)groundW * groundH * 4, 0.0f);
        Image img{ zero.data(), groundW, groundH, 1, PIXELFORMAT_UNCOMPRESSED_R32G32B32A32 };
        groundTex = LoadTextureFromImage(img);
        SetTextureFilter(groundTex, TEXTURE_FILTER_BILINEAR);
        SetTextureWrap(groundTex, TEXTURE_WRAP_CLAMP);
        g.dirtyX0 = g.dirtyZ0 = 0; g.dirtyX1 = g.nx - 1; g.dirtyZ1 = g.nz - 1;
    }
    if (g.dirtyX1 < 0) return;
    int x0 = std::max(0, g.dirtyX0), x1 = std::min(g.nx - 1, g.dirtyX1), z0 = std::max(0, g.dirtyZ0), z1 = std::min(g.nz - 1, g.dirtyZ1);
    int w = x1 - x0 + 1, h = z1 - z0 + 1;
    groundPixels.resize((size_t)w * h * 4);
    for (int k = 0; k < h; k++)
        for (int i = 0; i < w; i++) {
            size_t s = (size_t)(z0 + k) * g.nx + x0 + i, d = ((size_t)k * w + i) * 4;
            groundPixels[d] = g.h[s]; groundPixels[d + 1] = g.snow[s]; groundPixels[d + 2] = g.water[s]; groundPixels[d + 3] = g.flat[s];
        }
    UpdateTextureRec(groundTex, { (float)x0, (float)z0, (float)w, (float)h }, groundPixels.data());
    g.ClearDirty();
}

// ------------------------------------------------------------------------------------------ drawing
void View::SetupLights(int k) {   // 0 lit meshes, 1 immediate-mode batches, 2 skinned fighters, 3 ocean
    Shader& sh = ShaderK(k);
    RtLocs& L = rl[k];
    auto loc = [&](int l0, int l1, const char* n) { return k == 0 ? l0 : k == 1 ? l1 : GetShaderLocation(sh, n); };
    Vector3 moon = Vector3Normalize(Vector3Subtract(lightCam.target, lightCam.position));   // same direction the shadows are cast
    float flick0 = 0.85f + 0.15f * std::sin(time * 17.0f) * std::sin(time * 5.3f), flick1 = 0.85f + 0.15f * std::sin(time * 13.0f + 1.7f) * std::sin(time * 6.1f);
    Vector3 tp[2] = { R(torchWorld[0].x, torchWorld[0].y, torchWorld[0].z), R(torchWorld[1].x, torchWorld[1].y, torchWorld[1].z) };
    const Lighting lp = UnderSky(kLighting[std::clamp(lighting, 0, kLightingCount - 1)], skyCover, skyDark, skyFog);
    float ts = lp.torch;
    Vector3 tc[2] = { { 3.2f * flick0 * ts, 1.55f * flick0 * ts, 0.55f * flick0 * ts }, { 3.2f * flick1 * ts, 1.55f * flick1 * ts, 0.55f * flick1 * ts } };
    float fl = flash * 0.25f + lightning * 4.0f;
    Vector3 key = lp.keyColor;
    SetShaderValue(sh, L.keyColor, &key, SHADER_UNIFORM_VEC3);
    SetShaderValue(sh, GetShaderLocation(sh, "cloudCover"), &skyCover, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sh, GetShaderLocation(sh, "cloudDrift"), &cloudDrift, SHADER_UNIFORM_VEC2);
    SetShaderValue(sh, GetShaderLocation(sh, "cloudBase"), &cloudBase, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sh, L.keyTan, &lp.keyTan, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sh, L.ambTop, &lp.ambTop, SHADER_UNIFORM_VEC3);
    SetShaderValue(sh, L.ambBottom, &lp.ambBottom, SHADER_UNIFORM_VEC3);
    SetShaderValue(sh, L.fogColor, &lp.fogColor, SHADER_UNIFORM_VEC3);
    float fogD = lp.fogDensity * (rainOn > 0.5f ? 1.4f : 1.0f);   // falling rain adds its own haze
    SetShaderValue(sh, L.fogDensity, &fogD, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sh, L.skyZenith, &lp.skyZenith, SHADER_UNIFORM_VEC3);
    SetShaderValue(sh, L.skyHorizon, &lp.skyHorizon, SHADER_UNIFORM_VEC3);
    SetShaderValue(sh, loc(locView, locViewB, "viewPos"), &cam.position, SHADER_UNIFORM_VEC3);
    SetShaderValue(sh, loc(locMoonDir, locMoonDirB, "moonDir"), &moon, SHADER_UNIFORM_VEC3);
    SetShaderValueV(sh, loc(locTorch, locTorchB, "torchPos"), tp, SHADER_UNIFORM_VEC3, 2);
    SetShaderValueV(sh, loc(locTorchCol, locTorchColB, "torchCol"), tc, SHADER_UNIFORM_VEC3, 2);
    SetShaderValue(sh, loc(locFlash, locFlashB, "flash"), &fl, SHADER_UNIFORM_FLOAT);
    SetShaderValueMatrix(sh, loc(locLightVP, locLightVPB, "lightVP"), lightVP);
    // ray-traced scene
    int on = rayTracing ? 1 : 0;
    SetShaderValue(sh, L.rtOn, &on, SHADER_UNIFORM_INT);
    int self = -1, fsm = rayTracing ? 1 : 0;
    if (k != 2) SetShaderValue(sh, GetShaderLocation(sh, "selfGroup"), &self, SHADER_UNIFORM_INT);
    SetShaderValue(sh, GetShaderLocation(sh, "fighterShadowMap"), &fsm, SHADER_UNIFORM_INT);
    SetShaderValue(sh, L.capCount, &capCount, SHADER_UNIFORM_INT);
    if (capCount > 0) {
        SetShaderValueV(sh, L.capA, capA, SHADER_UNIFORM_VEC4, capCount);
        SetShaderValueV(sh, L.capB, capB, SHADER_UNIFORM_VEC4, capCount);
        SetShaderValueV(sh, L.capCol, capCol, SHADER_UNIFORM_VEC4, capCount);
    }
    SetShaderValueV(sh, L.bound, groupBound, SHADER_UNIFORM_VEC4, 3);
    SetShaderValueV(sh, L.groupEnd, groupEnd, SHADER_UNIFORM_INT, 3);
    SetShaderValue(sh, L.wetness, &wetness, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sh, L.snowCover, &snowCover, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sh, L.rain, &rainOn, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sh, L.time, &time, SHADER_UNIFORM_FLOAT);
    // textures: shadow map (10), wall albedo for reflections (11), water simulation (12)
    int slot = 10, slotWall = 11, slotWater = 12;
    rlActiveTextureSlot(10); rlEnableTexture(shadow.depth.id);
    rlActiveTextureSlot(11); rlEnableTexture(mats[Stage::SurfaceCount].diff.id ? mats[Stage::SurfaceCount].diff.id : rlGetTextureIdDefault());
    rlActiveTextureSlot(12); rlEnableTexture(waterTex.id ? waterTex.id : rlGetTextureIdDefault());
    rlActiveTextureSlot(0);
    rlEnableShader(sh.id);
    rlSetUniform(loc(locShadow, locShadowB, "shadowMap"), &slot, SHADER_UNIFORM_INT, 1);
    rlSetUniform(L.wallTex, &slotWall, SHADER_UNIFORM_INT, 1);
    rlSetUniform(L.waterTex, &slotWater, SHADER_UNIFORM_INT, 1);
    // stage scenery: wide shadow cascade (13), whether the courtyard walls exist, glTF normal maps off by default
    int slotWide = 13, walls = stage == Stage::Courtyard ? 1 : 0; float ngl = 0;
    rlActiveTextureSlot(13); rlEnableTexture(shadowWide.depth.id ? shadowWide.depth.id : rlGetTextureIdDefault()); rlActiveTextureSlot(0);
    rlEnableShader(sh.id);
    rlSetUniform(GetShaderLocation(sh, "shadowWide"), &slotWide, SHADER_UNIFORM_INT, 1);
    SetShaderValue(sh, GetShaderLocation(sh, "wallsOn"), &walls, SHADER_UNIFORM_INT);
    SetShaderValue(sh, GetShaderLocation(sh, "normalGl"), &ngl, SHADER_UNIFORM_FLOAT);
    SetShaderValueMatrix(sh, GetShaderLocation(sh, "lightVPWide"), lightVPWide);
    if (k == 0) {   // the deformable ground (14)
        int slotGround = 14;
        rlActiveTextureSlot(14); rlEnableTexture(groundTex.id ? groundTex.id : rlGetTextureIdDefault()); rlActiveTextureSlot(0);
        rlEnableShader(sh.id);
        rlSetUniform(GetShaderLocation(sh, "groundTex"), &slotGround, SHADER_UNIFORM_INT, 1);
        int slotLiquid = 15;   // the liquid film (blood) on the ground
        rlActiveTextureSlot(15); rlEnableTexture(liquidTex.id ? liquidTex.id : rlGetTextureIdDefault()); rlActiveTextureSlot(0);
        rlEnableShader(sh.id);
        rlSetUniform(GetShaderLocation(sh, "liquidTex"), &slotLiquid, SHADER_UNIFORM_INT, 1);
        Vector4 gr{ GroundSim::X0, GroundSim::Z0, GroundSim::X1, GroundSim::Z1 };
        Vector2 gt{ 1.0f / std::max(1, groundW), 1.0f / std::max(1, groundH) };
        SetShaderValue(sh, GetShaderLocation(sh, "groundRect"), &gr, SHADER_UNIFORM_VEC4);
        SetShaderValue(sh, GetShaderLocation(sh, "groundTexel"), &gt, SHADER_UNIFORM_VEC2);
    }
}

void View::SetSurface(int mode, float porosity, float puddles, int k) {
    Shader& sh = ShaderK(k);
    RtLocs& L = rl[k];
    SetShaderValue(sh, L.surfaceMode, &mode, SHADER_UNIFORM_INT);
    SetShaderValue(sh, L.porosity, &porosity, SHADER_UNIFORM_FLOAT);
    SetShaderValue(sh, L.puddles, &puddles, SHADER_UNIFORM_FLOAT);
}

void View::DrawPart(Mesh& m, Matrix t, Color c) {
    material.maps[MATERIAL_MAP_ALBEDO].color = c;
    material.maps[MATERIAL_MAP_ALBEDO].texture = { rlGetTextureIdDefault(), 1, 1, 1, 7 };
    DrawMesh(m, material, MatrixMultiply(t, Mirror()));
}

void View::DrawCapsuleM(Matrix base, float h, float r, Color c) {
    DrawPart(cyl, MatrixMultiply(MatrixMultiply(MatrixScale(r, 2 * h, r), MatrixTranslate(0, -h, 0)), base), c);
    DrawPart(sphere, MatrixMultiply(MatrixMultiply(MatrixScale(r, r, r), MatrixTranslate(0, h, 0)), base), c);
    DrawPart(sphere, MatrixMultiply(MatrixMultiply(MatrixScale(r, r, r), MatrixTranslate(0, -h, 0)), base), c);
}

void View::DrawStage(const FightFx& fx, bool casters) {
    // floor: one textured strip per surface zone, with the real scanned materials; over the fight area it is the
    // deformable ground (footprints, body marks, the snow layer, water standing in the prints)
    if (!casters) {
        UploadGround(fx);
        UploadLiquid(fx);
        float useMaps = 1;
        SetShaderValue(lit, locUseMaps, &useMaps, SHADER_UNIFORM_FLOAT);
        Vector2 one{ 1, 1 }, zero2{ 0, 0 };   // floors are mapped in world space (2.2 m per texture repeat) so pieces join seamlessly
        SetShaderValue(lit, locUv, &one, SHADER_UNIFORM_VEC2);
        SetShaderValue(lit, GetShaderLocation(lit, "uvOffset"), &zero2, SHADER_UNIFORM_VEC2);
        int locGround = GetShaderLocation(lit, "groundOn"), locSurf = GetShaderLocation(lit, "groundSurf");
        auto groundMode = [&](int g) { SetShaderValue(lit, locGround, &g, SHADER_UNIFORM_INT); };
        // the courtyard is walled; the open stages' ground runs on out of sight
        bool walled = stage == Stage::Courtyard;
        float zNear = walled ? -3.5f : -14.0f, zFar = walled ? 7.0f : (stage == Stage::Temple ? 8.0f : 7.2f);
        bool deform = groundTex.id && fx.ground.nx;
        auto flat = [&](float xa, float xb, float za, float zb) {
            if (xb - xa < 1e-4f || zb - za < 1e-4f) return;
            Matrix t = MatrixMultiply(MatrixScale(xb - xa, 1, zb - za), MatrixTranslate((xa + xb) / 2, 0, (za + zb) / 2));
            DrawMesh(plane, material, MatrixMultiply(t, Mirror()));
        };
        for (const ZoneSpan& z : Stage::Zones(walled ? -9.0f : -60.0f, walled ? 9.0f : 60.0f)) {
            int mi = (int)z.s;
            Mat& m = mats[mi].ok ? mats[mi] : mats[(int)Surface::Stone];
            int st = stageLoaded ? floorTex[stage][mi] : -1;   // each stage's own scanned version of the material
            const SurfacePhysics& sp = PhysicsOf(z.s);
            SetSurface(z.s == Surface::Water ? 0 : 2, sp.porosity, sp.puddles);   // the stream bed is under water already
            material.maps[MATERIAL_MAP_ALBEDO].texture = st >= 0 ? stageTex[st].d : m.diff;
            material.maps[MATERIAL_MAP_NORMAL].texture = st >= 0 ? stageTex[st].n : m.nor;
            material.maps[MATERIAL_MAP_ROUGHNESS].texture = st >= 0 ? stageTex[st].a : m.arm;
            material.maps[MATERIAL_MAP_ALBEDO].color = WHITE;
            SetShaderValue(lit, locSurf, &mi, SHADER_UNIFORM_INT);
            groundMode(1);
            float a = std::max(z.x0, GroundSim::X0), b = std::min(z.x1, GroundSim::X1);
            if (!deform || z.s == Surface::Water || b <= a) { flat(z.x0, z.x1, zNear, zFar); continue; }
            // around the ground field: plain planes
            flat(z.x0, a, zNear, zFar); flat(b, z.x1, zNear, zFar);
            flat(a, b, zNear, GroundSim::Z0); flat(a, b, GroundSim::Z1, zFar);
            // over it: 4 cm tiles that follow the simulated ground
            groundMode(2);
            int n = std::max(1, (int)std::ceil(b - a - 1e-3f));
            float tw = (b - a) / n;
            for (int i = 0; i < n; i++)
                DrawMesh(groundTile, material, MatrixMultiply(MatrixMultiply(MatrixScale(tw, 1, 1), MatrixTranslate(a + (i + 0.5f) * tw, 0, 0)), Mirror()));
        }
        groundMode(0);
        // walls: scanned castle stone
        Mat& wm = mats[Stage::SurfaceCount];
        if (wm.ok && walled) {
            SetSurface(2, 0.4f, 0);
            material.maps[MATERIAL_MAP_ALBEDO].texture = wm.diff;
            material.maps[MATERIAL_MAP_NORMAL].texture = wm.nor;
            material.maps[MATERIAL_MAP_ROUGHNESS].texture = wm.arm;
            Vector2 uvB{ 18.0f / 2.5f, 2.4f / 2.5f }, off{ 0, 0 };
            SetShaderValue(lit, locUv, &uvB, SHADER_UNIFORM_VEC2);
            SetShaderValue(lit, GetShaderLocation(lit, "uvOffset"), &off, SHADER_UNIFORM_VEC2);
            DrawMesh(cube, material, MatrixMultiply(MatrixMultiply(MatrixScale(18.6f, 2.4f, 0.6f), MatrixTranslate(0, 1.2f, 7.3f)), Mirror()));
            Vector2 uvS{ 10.5f / 2.5f, 2.4f / 2.5f };
            SetShaderValue(lit, locUv, &uvS, SHADER_UNIFORM_VEC2);
            for (float sx : { -1.0f, 1.0f })
                DrawMesh(cube, material, MatrixMultiply(MatrixMultiply(MatrixScale(0.6f, 2.4f, 10.6f), MatrixTranslate(sx * 7.6f, 1.2f, 1.75f)), Mirror()));
        }
        SetSurface(0);
        useMaps = 0;
        SetShaderValue(lit, locUseMaps, &useMaps, SHADER_UNIFORM_FLOAT);
        material.maps[MATERIAL_MAP_ALBEDO].texture = { rlGetTextureIdDefault(), 1, 1, 1, 7 };
    } else if (stage == Stage::Courtyard) {
        DrawMesh(cube, material, MatrixMultiply(MatrixMultiply(MatrixScale(18.6f, 2.4f, 0.6f), MatrixTranslate(0, 1.2f, 7.3f)), Mirror()));
        for (float sx : { -1.0f, 1.0f })
            DrawMesh(cube, material, MatrixMultiply(MatrixMultiply(MatrixScale(0.6f, 2.4f, 10.6f), MatrixTranslate(sx * 7.6f, 1.2f, 1.75f)), Mirror()));
    }
    // braziers (iron stands with a bowl of fire): physical bodies, drawn where the physics has them
    float ironRough = 0.45f, def = 0.6f;
    if (!casters) SetShaderValue(lit, rl[0].roughness, &ironRough, SHADER_UNIFORM_FLOAT);
    for (int i = 0; i < 2; i++) {
        BonePose bp;
        Matrix base = MatrixTranslate(i ? TorchX : -TorchX, 0, TorchZ);
        if (fx.BrazierPose(i, bp)) base = MatrixMultiply(QuaternionToMatrix({ bp.rot[0], bp.rot[1], bp.rot[2], bp.rot[3] }), MatrixTranslate(bp.pos.x, bp.pos.y, bp.pos.z));
        Color iron{ 40, 36, 34, 255 };
        DrawPart(cyl, MatrixMultiply(MatrixScale(0.03f, 1.05f, 0.03f), base), iron);
        DrawPart(cyl, MatrixMultiply(MatrixMultiply(MatrixScale(0.22f, 0.14f, 0.22f), MatrixTranslate(0, 1.02f, 0)), base), iron);
        DrawPart(cyl, MatrixMultiply(MatrixScale(0.2f, 0.024f, 0.2f), base), iron);
    }
    if (!casters) SetShaderValue(lit, rl[0].roughness, &def, SHADER_UNIFORM_FLOAT);
}

void View::DrawFighter(const FightFx& fx, int p, const Look& look, bool casters) {
    if (!fx.RagdollActive(p)) return;
    BonePose b[FightFx::BoneCount];
    fx.RagdollPose(p, b);
    float soaked = fx.weather.soaked[p];
    float clothRough = 0.75f, skinRough = 0.55f - soaked * 0.3f;   // wet skin shines
    auto rough = [&](float r) { if (!casters) SetShaderValue(lit, rl[0].roughness, &r, SHADER_UNIFORM_FLOAT); };
    for (int i = 0; i < FightFx::BoneCount; i++) {
        FightFx::PartDims d = fx.PartShape(p, i);
        Matrix base = MatrixMultiply(QuaternionToMatrix({ b[i].rot[0], b[i].rot[1], b[i].rot[2], b[i].rot[3] }), MatrixTranslate(b[i].pos.x, b[i].pos.y, b[i].pos.z));
        Color c = FighterColor(fx, p, i, look);
        bool skin = i == FightFx::Head || i == FightFx::ForearmL || i == FightFx::ForearmR;
        rough(skin ? skinRough : clothRough);
        if (!casters) SetSurface(skin ? 4 : 5);   // skin scatters light under the surface; cloth has a fibre sheen
        if (d.shape == 0) DrawPart(cube, MatrixMultiply(MatrixScale(2 * d.a, 2 * d.b, 2 * d.c), base), c);
        else if (d.shape == 1) DrawCapsuleM(base, d.a, d.b, c);
        else DrawPart(sphere, MatrixMultiply(MatrixScale(d.a, d.a * 1.12f, d.a * 0.92f), base), c);
        if (casters) continue;
        // details: hair and headband, hand wraps, feet, belt
        rough(clothRough);
        SetSurface(5);
        if (i == FightFx::Head) {
            DrawPart(sphere, MatrixMultiply(MatrixMultiply(MatrixScale(d.a * 1.04f, d.a * 0.9f, d.a * 0.98f), MatrixTranslate(-0.012f, 0.03f, 0)), base), Mix(look.hair, { 0, 0, 0, 255 }, soaked * 0.3f));
            DrawPart(cyl, MatrixMultiply(MatrixMultiply(MatrixScale(d.a * 1.07f, 0.03f, d.a * 0.99f), MatrixTranslate(0, 0.035f, 0)), base), look.band);
        }
        if (i == FightFx::ForearmL || i == FightFx::ForearmR)
            DrawPart(sphere, MatrixMultiply(MatrixMultiply(MatrixScale(0.052f, 0.06f, 0.045f), MatrixTranslate(0, -d.a - 0.02f, 0)), base), Mix(look.hands, { 105, 8, 8, 255 }, fx.damage[p].bloodCover[1] * 0.4f));
        if (i == FightFx::ShinL || i == FightFx::ShinR)
            DrawPart(cube, MatrixMultiply(MatrixMultiply(MatrixScale(0.25f, 0.07f, 0.1f), MatrixTranslate(0.06f, -d.a - d.b + 0.02f, 0)), base), look.feet);
        if (i == FightFx::Abdomen)
            DrawPart(cyl, MatrixMultiply(MatrixMultiply(MatrixScale(d.b * 1.06f, 0.05f, d.b * 1.06f), MatrixTranslate(0, -d.a - 0.03f, 0)), base), { 18, 16, 16, 255 });
    }
    float def = 0.6f; if (!casters) { SetShaderValue(lit, rl[0].roughness, &def, SHADER_UNIFORM_FLOAT); SetSurface(0); }
}

void View::DrawBlood(const FightFx& fx) {
    rlDrawRenderBatchActive();
    BeginShaderMode(litBatch);
    SetupLights(true);
    SetSurface(3, 0, 0, true);
    rlBegin(RL_TRIANGLES);
    // stains lie on the ground as the ground simulation has shaped it (in prints, over rims, on the snow layer)
    auto groundY = [&](float x, float z) {
        const GroundSim& g = fx.ground;
        if (!g.nx) return 0.0f;
        float edge = std::clamp(std::min({ x - GroundSim::X0, GroundSim::X1 - x, z - GroundSim::Z0, GroundSim::Z1 - z }) / 0.8f, 0.0f, 1.0f);
        return edge > 0 ? (g.DepthAt(x, z) + g.SnowAt(x, z)) * edge : 0.0f;
    };
    // a stain: N-gon whose edge is ragged by the material's texture (seeded per stain)
    auto disc = [&](float x, float y, float z, float r, float stretch, float angle, Color c, bool wall, float lift, float irregular, uint32_t seed, float rough, float soaked) {
        const int N = 16;
        float jitter[N + 1];
        for (int k = 0; k < N; k++) jitter[k] = 1 + irregular * 0.5f * (Hash01(seed, k) - 0.5f) * 2;
        jitter[N] = jitter[0];
        float ca = std::cos(angle), sa = std::sin(angle);
        for (int k = 0; k < N; k++) {
            float a0 = k * 6.2832f / N, a1 = (k + 1) * 6.2832f / N;
            float r0 = r * jitter[k], r1 = r * jitter[k + 1];
            float u0 = std::cos(a0) * r0 * stretch, v0 = std::sin(a0) * r0, u1 = std::cos(a1) * r1 * stretch, v1 = std::sin(a1) * r1;
            float px0 = u0 * ca - v0 * sa, pz0 = u0 * sa + v0 * ca, px1 = u1 * ca - v1 * sa, pz1 = u1 * sa + v1 * ca;
            rlColor4ub(c.r, c.g, c.b, c.a);
            rlTexCoord2f(rough, soaked);
            if (!wall) {
                rlNormal3f(0, 1, 0);
                Vector3 c0 = R(x, y + lift + groundY(x, z), z), a = R(x + px0, y + lift + groundY(x + px0, z + pz0), z + pz0), b2 = R(x + px1, y + lift + groundY(x + px1, z + pz1), z + pz1);
                rlVertex3f(c0.x, c0.y, c0.z); rlVertex3f(a.x, a.y, a.z); rlVertex3f(b2.x, b2.y, b2.z);
            } else {
                float nx = x > 0 ? -1.0f : 1.0f;
                rlNormal3f(nx, 0, 0);
                Vector3 c0 = R(x + nx * lift, y, z), a = R(x + nx * lift, y + px0, z + pz0), b2 = R(x + nx * lift, y + px1, z + pz1);
                rlVertex3f(c0.x, c0.y, c0.z); rlVertex3f(a.x, a.y, a.z); rlVertex3f(b2.x, b2.y, b2.z);
            }
        }
    };
    int idx = 0;
    for (const Decal& d : fx.decals) {
        const SurfacePhysics& sp = PhysicsOf(d.surface);
        float wet = d.wetness;
        Color fresh{ 186, 10, 14, 255 }, dry{ 112, 16, 14, 255 };   // fresh blood is bright red (oxygenated); it darkens as it dries
        Color c = Mix(dry, fresh, (wet - 0.2f) / 0.8f);
        c = Mix(c, SoakedBlood(d.surface), d.absorbed * 0.65f);
        c = Mix(c, { 170, 50, 50, 255 }, d.diluted * 0.55f);   // rain-thinned: pinker
        unsigned char alpha = (unsigned char)(std::clamp(d.opacity, 0.0f, 1.0f) * (d.kind == Decal::Footprint ? 170 : 235));
        c.a = alpha;
        // fresh blood on a sealed surface is a glossy liquid; soaked-in or dried blood is matte
        float rough = d.onWall ? 0.5f : std::clamp(0.06f + 0.75f * std::max(d.absorbed, 1 - (wet - 0.2f) / 0.8f), 0.06f, 0.85f);
        float irr = d.onWall ? 0.35f : sp.irregular;
        float lift = 0.0015f + (idx++ % 50) * 0.00002f;
        if (d.kind == Decal::Footprint) {
            if (d.coat) {   // a print of what the sole carried: water, mud, sand, snow
                static const Color coatCol[5] = { {}, { 26, 24, 22, 255 }, { 52, 36, 23, 255 }, { 176, 148, 108, 255 }, { 228, 231, 238, 255 } };
                static const float coatRough[5] = { 0, 0.1f, 0.4f, 0.95f, 0.65f };
                c = coatCol[d.coat];
                if (d.coat == 2) c = Mix({ 104, 82, 60, 255 }, c, d.wetness);   // mud dries paler
                c.a = (unsigned char)(std::clamp(d.opacity, 0.0f, 1.0f) * (d.coat == 1 ? 110 : 210));
                rough = d.coat == 2 ? 0.4f + 0.5f * (1 - d.wetness) : coatRough[d.coat];
            }
            // the sole: ball and toes ahead, the heel behind
            float ca = std::cos(d.angle), sa = std::sin(d.angle);
            disc(d.x + ca * 0.04f, 0, d.z + sa * 0.04f, 0.046f, 1.45f, d.angle, c, false, lift, irr * 0.6f, d.seed, rough, d.absorbed);
            disc(d.x - ca * 0.075f, 0, d.z - sa * 0.075f, 0.033f, 1.2f, d.angle, c, false, lift, irr * 0.6f, d.seed ^ 9, rough, d.absorbed);
            continue;
        }
        if (d.kind == Decal::Beads) {   // drops held on blades of grass, a few cm up
            for (int k = 0; k < 5; k++) {
                float ox = (Hash01(d.seed, k * 3) - 0.5f) * d.radius * 2, oz = (Hash01(d.seed, k * 3 + 1) - 0.5f) * d.radius * 2;
                disc(d.x + ox, 0.02f + Hash01(d.seed, k * 3 + 2) * 0.04f, d.z + oz, 0.0025f, 1, 0, c, false, 0, 0.2f, d.seed + k, 0.08f, 0);
            }
            continue;
        }
        float y = d.onWall ? d.y : 0;
        if (!d.onWall && d.surface == Surface::Snow && d.absorbed > 0.3f) {   // melt water carries a pink halo out through the snow
            Color halo{ 205, 70, 85, (unsigned char)(alpha * 0.45f) };
            disc(d.x, 0, d.z, d.radius * 1.4f, d.stretch, d.angle, halo, false, lift - 0.0004f, irr, d.seed ^ 77, 0.7f, 1);
        }
        if (!d.onWall && irr > 0.6f && d.radius > 0.006f) {   // gravel and grass break a stain into blotches
            for (int k = 0; k < 4; k++) {
                float ox = (Hash01(d.seed, k * 2) - 0.5f) * d.radius * 1.2f, oz = (Hash01(d.seed, k * 2 + 1) - 0.5f) * d.radius * 1.2f;
                disc(d.x + ox, 0, d.z + oz, d.radius * (0.4f + 0.3f * Hash01(d.seed, k + 9)), d.stretch, d.angle, c, false, lift, irr, d.seed + k * 13, rough, d.absorbed);
            }
            continue;
        }
        disc(d.x, y, d.z, d.radius, d.stretch, d.angle, c, d.onWall, lift, irr, d.seed, rough, d.absorbed);
    }
    for (const Droplet& d : fx.droplets) {   // liquid films still spreading: glossy
        if (d.state != Droplet::Floor) continue;
        Color c{ 190, 10, 14, 240 }; c = Mix(c, { 215, 70, 70, 240 }, d.diluted * 0.55f);
        disc(d.p.x, 0, d.p.z, std::max(d.spread, 0.003f), d.stretch * (1.0f + std::hypot(d.v.x, d.v.z) * 6), d.angle, c, false, 0.003f, 0, 0, 0.05f, 0);
    }
    rlEnd();
    rlDrawRenderBatchActive();
    SetSurface(0, 0, 0, true);
    EndShaderMode();
    // flying drops
    Glow(particleLight);
    for (const Droplet& d : fx.droplets) {
        if (d.state == Droplet::Floor || d.state == Droplet::Body) continue;   // body blood is drawn as cover on the skin
        // a drop in flight is drawn as a short streak along its path (the motion blur an eye or a camera sees in a
        // 60th of a second), so an arterial jet reads as a stream breaking into drops, not a cloud of specks
        float r = std::max(d.radius * 1.3f, 0.002f);
        float sp = std::sqrt(d.v.x * d.v.x + d.v.y * d.v.y + d.v.z * d.v.z);
        if (d.state == Droplet::Air && sp > 0.3f) {
            float len = std::clamp(sp * 0.012f, 0.004f, 0.06f) / sp;
            Vector3 a = R(d.p.x, d.p.y, d.p.z), b = R(d.p.x - d.v.x * len, d.p.y - d.v.y * len, d.p.z - d.v.z * len);
            DrawCylinderEx(a, b, r, r * 0.55f, 5, { 205, 12, 16, 255 });   // bright red
        } else DrawCubeV(R(d.p.x, d.p.y, d.p.z), { r * 1.4f, r * 1.4f, r * 1.4f }, { 205, 12, 16, 255 });
    }
    EndShaderMode();
}

void View::Glow(float intensity) {
    BeginShaderMode(glowShader);
    SetShaderValue(glowShader, GetShaderLocation(glowShader, "intensity"), &intensity, SHADER_UNIFORM_FLOAT);
}

void View::DrawWater(const FightFx& fx) {
    if (fx.water.spans.empty()) return;
    UploadWater(fx);
    Vector4 rect{ fx.water.x0, WaterSim::Z0, fx.water.x0 + fx.water.nx * WaterSim::Cell, WaterSim::Z0 + fx.water.nz * WaterSim::Cell };
    Vector2 texel{ 1.0f / std::max(1, fx.water.nx), 1.0f / std::max(1, fx.water.nz) };
    SetupLights(false);
    SetShaderValue(lit, rl[0].waterRect, &rect, SHADER_UNIFORM_VEC4);
    SetShaderValue(lit, rl[0].waterTexel, &texel, SHADER_UNIFORM_VEC2);
    SetSurface(1);
    rlDisableDepthMask();
    for (const ZoneSpan& z : fx.water.spans) {
        float xa = std::max(z.x0, -7.3f), xb = std::min(z.x1, 7.3f);
        if (xb <= xa) continue;
        DrawPart(plane, MatrixMultiply(MatrixScale(xb - xa, 1, 10.5f), MatrixTranslate((xa + xb) / 2, WaterSim::Depth, 1.75f)), WHITE);
    }
    rlEnableDepthMask();
    SetSurface(0);
}

void View::DrawWeather(const FightFx& fx) {
    const WeatherSim& w = fx.weather;
    Glow(particleLight);
    // raindrops as the streak a falling drop draws during a 1/50 s exposure
    for (const auto& q : w.drops) {
        Vector3 a = R(q.x, q.y, q.z);
        if (q.r > 0.0019f || q.lying) {   // snowflake
            float s = q.r * 2.2f * (q.lying ? std::max(0.0f, 1 - q.life / 7) : 1.0f);
            if (s > 0.0005f) DrawCubeV(a, { s, s * 0.6f, s }, { 235, 240, 250, 230 });
            continue;
        }
        Vector3 b = R(q.x - q.vx * 0.03f, q.y - q.vy * 0.03f, q.z - q.vz * 0.03f);
        // lit by the torches when close to one, otherwise faint blue-grey against the night
        float t = 0;
        for (const Vector3& tw : torchWorld) { float dx = q.x - tw.x, dy = q.y - tw.y, dz = q.z - tw.z; t = std::max(t, 1.0f / (1.0f + (dx * dx + dy * dy + dz * dz) * 0.6f)); }
        Color c = Mix({ 175, 195, 235, 150 }, { 255, 200, 140, 210 }, t);
        DrawLine3D(a, b, c);
    }
    for (const Spray& s : w.splash) DrawCubeV(R(s.x, s.y, s.z), { 0.004f, 0.004f, 0.004f }, { 190, 205, 235, 170 });
    for (const Spray& s : fx.water.spray) {
        float r = std::max(0.003f, s.r * 2.2f);
        DrawCubeV(R(s.x, s.y, s.z), { r, r, r }, s.blood ? Color{ 200, 90, 95, 210 } : Color{ 205, 220, 240, 200 });
    }
    EndShaderMode();
}

void View::DrawClouds() {
    const Lighting lp = UnderSky(kLighting[std::clamp(lighting, 0, kLightingCount - 1)], skyCover, skyDark, skyFog);
    int cw = std::max(1, targetW / 2), ch = std::max(1, targetH / 2);
    if (!cloudRT.id || cloudRT.texture.width != cw || cloudRT.texture.height != ch) {
        if (cloudRT.id) UnloadRenderTexture(cloudRT);
        cloudRT = MakeTarget(cw, ch, false, PIXELFORMAT_UNCOMPRESSED_R16G16B16A16);
    }
    Vector3 fwd = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
    Vector3 right = Vector3Normalize(Vector3CrossProduct(fwd, cam.up)), up = Vector3CrossProduct(right, fwd);
    float th = std::tan(cam.fovy * DEG2RAD * 0.5f);
    Vector2 tanHalf{ th * targetW / (float)targetH, th }, res{ (float)cw, (float)ch };
    Vector3 kfw = KeyFrom(); Vector3 keyTo = Vector3Normalize(R(kfw.x, kfw.y, kfw.z));
    float flashL = lightning * 6.0f;
    auto set = [&](const char* n, const void* v, int type) { SetShaderValue(cloudShader, GetShaderLocation(cloudShader, n), v, type); };
    set("res", &res, SHADER_UNIFORM_VEC2); set("tanHalf", &tanHalf, SHADER_UNIFORM_VEC2); set("camPos", &cam.position, SHADER_UNIFORM_VEC3);
    set("camFwd", &fwd, SHADER_UNIFORM_VEC3); set("camRight", &right, SHADER_UNIFORM_VEC3); set("camUp", &up, SHADER_UNIFORM_VEC3);
    set("keyDirTo", &keyTo, SHADER_UNIFORM_VEC3); set("keyColor", &lp.keyColor, SHADER_UNIFORM_VEC3);
    set("skyZenith", &lp.skyZenith, SHADER_UNIFORM_VEC3); set("skyHorizon", &lp.skyHorizon, SHADER_UNIFORM_VEC3); set("ambBottom", &lp.ambBottom, SHADER_UNIFORM_VEC3);
    set("cloudCover", &skyCover, SHADER_UNIFORM_FLOAT); set("cloudDark", &skyDark, SHADER_UNIFORM_FLOAT); set("cloudDrift", &cloudDrift, SHADER_UNIFORM_VEC2);
    set("cloudBase", &cloudBase, SHADER_UNIFORM_FLOAT); set("cloudTop", &cloudTop, SHADER_UNIFORM_FLOAT); set("time", &time, SHADER_UNIFORM_FLOAT); set("flashL", &flashL, SHADER_UNIFORM_FLOAT);
    BeginTextureMode(cloudRT);
    ClearBackground({ 0, 0, 0, 255 });
    BeginShaderMode(cloudShader);
    rlDisableColorBlend();   // the alpha channel carries transmittance, it must not blend
    DrawTexturePro({ rlGetTextureIdDefault(), 1, 1, 1, 7 }, { 0, 0, 1, 1 }, { 0, 0, (float)cw, (float)ch }, { 0, 0 }, 0, WHITE);
    EndShaderMode();
    rlEnableColorBlend();
    EndTextureMode();
}

void View::DrawSky() {
    const Lighting lp = UnderSky(kLighting[std::clamp(lighting, 0, kLightingCount - 1)], skyCover, skyDark, skyFog);
    Vector3 fwd = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
    Vector3 right = Vector3Normalize(Vector3CrossProduct(fwd, cam.up)), up = Vector3CrossProduct(right, fwd);
    float th = std::tan(cam.fovy * DEG2RAD * 0.5f);
    Vector2 tanHalf{ th * targetW / (float)targetH, th }, res{ (float)targetW, (float)targetH };
    Vector3 kfw = KeyFrom(); Vector3 keyTo = Vector3Normalize(R(kfw.x, kfw.y, kfw.z));
    float stars = lp.stars, clouds = cloudRT.id ? 1.0f : 0.0f, disc = lp.discGain;
    Vector3 key = lp.keyColor;
    auto set = [&](const char* n, const void* v, int type) { SetShaderValue(skyShader, GetShaderLocation(skyShader, n), v, type); };
    set("res", &res, SHADER_UNIFORM_VEC2); set("tanHalf", &tanHalf, SHADER_UNIFORM_VEC2);
    set("camFwd", &fwd, SHADER_UNIFORM_VEC3); set("camRight", &right, SHADER_UNIFORM_VEC3); set("camUp", &up, SHADER_UNIFORM_VEC3);
    set("keyDirTo", &keyTo, SHADER_UNIFORM_VEC3); set("keyColor", &key, SHADER_UNIFORM_VEC3);
    set("skyZenith", &lp.skyZenith, SHADER_UNIFORM_VEC3); set("skyHorizon", &lp.skyHorizon, SHADER_UNIFORM_VEC3); set("fogColor", &lp.fogColor, SHADER_UNIFORM_VEC3);
    set("stars", &stars, SHADER_UNIFORM_FLOAT); set("clouds", &clouds, SHADER_UNIFORM_FLOAT); set("time", &time, SHADER_UNIFORM_FLOAT); set("discGain", &disc, SHADER_UNIFORM_FLOAT);
    BeginShaderMode(skyShader);
    DrawTexturePro(cloudRT.id ? cloudRT.texture : Texture2D{ rlGetTextureIdDefault(), 1, 1, 1, 7 }, { 0, 0, 1, 1 }, { 0, 0, (float)targetW, (float)targetH }, { 0, 0 }, 0, WHITE);
    EndShaderMode();
}

void View::PostProcess() {
    const Lighting lp = UnderSky(kLighting[std::clamp(lighting, 0, kLightingCount - 1)], skyCover, skyDark, skyFog);
    // bloom: a chain of half-size blurs of the HDR image, added back up
    Texture2D src = hdr.texture;
    for (auto& b : bloom) {
        BeginTextureMode(b);
        ClearBackground(BLACK);
        Vector2 texel{ 1.0f / src.width, 1.0f / src.height };
        SetShaderValue(downShader, GetShaderLocation(downShader, "texel"), &texel, SHADER_UNIFORM_VEC2);
        BeginShaderMode(downShader); Blit(src, b.texture.width, b.texture.height); EndShaderMode();
        EndTextureMode();
        src = b.texture;
    }
    for (int i = 4; i >= 0; i--) {
        BeginTextureMode(bloom[i]);
        Vector2 texel{ 1.0f / bloom[i + 1].texture.width, 1.0f / bloom[i + 1].texture.height };
        SetShaderValue(upShader, GetShaderLocation(upShader, "texel"), &texel, SHADER_UNIFORM_VEC2);
        BeginBlendMode(BLEND_ADDITIVE);
        BeginShaderMode(upShader); Blit(bloom[i + 1].texture, bloom[i].texture.width, bloom[i].texture.height); EndShaderMode();
        EndBlendMode();
        EndTextureMode();
    }
    // composite: bloom, torch glow in the air, exposure, tone mapping, grade
    Shader& c = compositeShader;
    auto set = [&](const char* n, const void* v, int type) { SetShaderValue(c, GetShaderLocation(c, n), v, type); };
    Vector3 fwd = Vector3Normalize(Vector3Subtract(cam.target, cam.position));
    Vector3 right = Vector3Normalize(Vector3CrossProduct(fwd, cam.up)), up = Vector3CrossProduct(right, fwd);
    float th = std::tan(cam.fovy * DEG2RAD * 0.5f);
    Vector2 tanHalf{ th * targetW / (float)targetH, th }, res{ (float)targetW, (float)targetH };
    float flick0 = 0.85f + 0.15f * std::sin(time * 17.0f) * std::sin(time * 5.3f), flick1 = 0.85f + 0.15f * std::sin(time * 13.0f + 1.7f) * std::sin(time * 6.1f);
    Vector3 tp[2] = { R(torchWorld[0].x, torchWorld[0].y - 0.08f, torchWorld[0].z), R(torchWorld[1].x, torchWorld[1].y - 0.08f, torchWorld[1].z) };
    Vector3 tc[2] = { { 3.2f * flick0 * lp.torch, 1.55f * flick0 * lp.torch, 0.55f * flick0 * lp.torch }, { 3.2f * flick1 * lp.torch, 1.55f * flick1 * lp.torch, 0.55f * flick1 * lp.torch } };
    float exposure = lp.exposure, bloomStrength = 0.05f, scatter = lp.scatter * (weather == 1 ? 1.5f : weather == 2 ? 1.3f : 1.0f);
    float saturation = 1.06f, contrast = 0.12f;
    set("exposure", &exposure, SHADER_UNIFORM_FLOAT); set("bloomStrength", &bloomStrength, SHADER_UNIFORM_FLOAT); set("scatter", &scatter, SHADER_UNIFORM_FLOAT);
    set("saturation", &saturation, SHADER_UNIFORM_FLOAT); set("contrast", &contrast, SHADER_UNIFORM_FLOAT); set("time", &time, SHADER_UNIFORM_FLOAT);
    set("camPos", &cam.position, SHADER_UNIFORM_VEC3); set("camFwd", &fwd, SHADER_UNIFORM_VEC3); set("camRight", &right, SHADER_UNIFORM_VEC3); set("camUp", &up, SHADER_UNIFORM_VEC3);
    set("tanHalf", &tanHalf, SHADER_UNIFORM_VEC2); set("res", &res, SHADER_UNIFORM_VEC2);
    Vector2 nf{ 0.05f, 6000.0f }; set("nearFar", &nf, SHADER_UNIFORM_VEC2);
    SetShaderValueV(c, GetShaderLocation(c, "torchPos"), tp, SHADER_UNIFORM_VEC3, 2);
    SetShaderValueV(c, GetShaderLocation(c, "torchCol"), tc, SHADER_UNIFORM_VEC3, 2);
    BeginTextureMode(ldr);
    BeginShaderMode(c);
    SetShaderValueTexture(c, GetShaderLocation(c, "bloomTex"), bloom[0].texture);
    SetShaderValueTexture(c, GetShaderLocation(c, "depthTex"), Texture2D{ hdr.depth.id, targetW, targetH, 1, 19 });
    Blit(hdr.texture, targetW, targetH);
    EndShaderMode();
    EndTextureMode();
    // anti-aliasing onto the screen
    Vector2 rcp{ 1.0f / targetW, 1.0f / targetH };
    SetShaderValue(fxaaShader, GetShaderLocation(fxaaShader, "rcp"), &rcp, SHADER_UNIFORM_VEC2);
    BeginShaderMode(fxaaShader);
    Blit(ldr.texture, GetScreenWidth(), GetScreenHeight());
    EndShaderMode();
}

void View::DrawWorld(const MatchState& s, const FightFx& fx, const Look looks[2], bool casters) {
    for (int p = 0; p < 2; p++) {   // nearest first: fewer shaded pixels behind them
        if (models[p].ok && fx.RagdollActive(p)) DrawSkinned(fx, p, casters);
        else DrawFighter(fx, p, looks[p], casters);   // simple shapes if the models are missing
    }
    DrawStage(fx, casters);
    // debris
    for (const auto& d : fx.DebrisPoses()) {
        Matrix t = MatrixMultiply(MatrixMultiply(MatrixScale(d.size * 2, d.size * 1.4f, d.size * 1.8f), QuaternionToMatrix({ d.rot[0], d.rot[1], d.rot[2], d.rot[3] })), MatrixTranslate(d.pos.x, d.pos.y, d.pos.z));
        Color c = SurfaceDust(d.surface); c.a = 255;
        DrawPart(cube, t, c);
    }
    (void)s;
}

void View::Draw(const MatchState& s, const FightFx& fx, const Look looks[2], bool demo) {
    rlDisableBackfaceCulling();
    BuildRtScene(fx, looks);
    weather = fx.weather.kind;
    {   // the sky from the weather simulation; the overcast and storm presets keep their sky covered
        const Lighting& preset = kLighting[std::clamp(lighting, 0, kLightingCount - 1)];
        const WeatherSim& w = fx.weather;
        bool presetCloudy = preset.clouds > 1.2f;
        skyCover = std::max(w.cloudCover, presetCloudy ? 0.93f : 0.0f);
        skyDark = std::max(w.cloudDark, presetCloudy ? (preset.clouds > 1.9f ? 0.85f : 0.5f) : 0.0f);
        skyFog = w.fog;
        // fair-weather cumulus sit ~1.2 km up; overcast and rain lower the base, a thunderstorm towers to 8 km
        cloudBase = 1300.0f - 650.0f * skyDark;
        cloudTop = cloudBase + 1600.0f + 2200.0f * skyCover * skyDark + (w.state == WeatherSim::SkyStorm ? 3500.0f : 0.0f);
        float dt = std::clamp(time - lastSkyTime, 0.0f, 0.1f); lastSkyTime = time;
        float aloft = (w.wind + w.gust) * 3.0f + 4.0f;   // winds at cloud height blow harder than at the ground
        cloudDrift.x -= aloft * dt; cloudDrift.y += aloft * 0.25f * dt;
        windNow = w.wind + w.gust;
        float seaTarget = std::clamp(0.55f + 0.3f * w.wind, 0.5f, 2.4f);
        seaState += (seaTarget - seaState) * std::min(1.0f, dt / 25.0f);
    }
    const Lighting lp = UnderSky(kLighting[std::clamp(lighting, 0, kLightingCount - 1)], skyCover, skyDark, skyFog);
    Vector3 kf = KeyFrom();
    float midX = (s.p[0].x + s.p[1].x) * 0.0005f, span = std::fabs(s.p[0].x - s.p[1].x) * 0.001f;
    lightCam.target = rayTracing ? R(midX, 0.8f, 0.0f) : R(cameraX, 0.8f, 1.2f);
    lightCam.position = Vector3Add(lightCam.target, Vector3Scale(R(kf.x, kf.y, kf.z), 16.0f));   // the sun or moon's direction
    lightCam.up = { 0, 1, 0 }; lightCam.projection = CAMERA_ORTHOGRAPHIC;
    // with ray tracing the shadow map only holds the two fighters' real bodies, framed tightly around them
    lightCam.fovy = rayTracing ? std::clamp(span + 3.2f, 4.0f, 12.0f) : 22.0f;
    particleLight = (lp.ambTop.x + lp.ambTop.y + lp.ambTop.z) / 3 * 1.5f + (lp.keyColor.x + lp.keyColor.y + lp.keyColor.z) / 3 * 0.3f * std::max(kf.y, 0.1f);
    {
        // 1. shadow map from the sun or moon: the whole scene without ray tracing; with it, just the fighters
        BeginTextureMode(shadow);   // raylib restores the (DPI-scaled) screen viewport afterwards
        ClearBackground(WHITE);
        BeginMode3D(lightCam);
        lightVP = MatrixMultiply(rlGetMatrixModelview(), rlGetMatrixProjection());
        if (rayTracing) {
            for (int p = 0; p < 2; p++) {
                if (models[p].ok && fx.RagdollActive(p)) DrawSkinned(fx, p, true);
                else DrawFighter(fx, p, looks[p], true);
            }
            cullCentre = { midX, 0, 0 }; cullRadius = span * 0.5f + 6.0f;
            DrawStageSet(true);
            cullRadius = 0;
        } else DrawWorld(s, fx, looks, true);
        EndMode3D();
        EndTextureMode();
        // the wide cascade: the stage's buildings, rocks and trees
        if (rayTracing && stage != Stage::Courtyard) {
            lightCamWide.target = R(0, 2, 8);
            lightCamWide.position = Vector3Add(lightCamWide.target, Vector3Scale(R(kf.x, kf.y, kf.z), 120.0f));
            lightCamWide.up = { 0, 1, 0 }; lightCamWide.fovy = 70; lightCamWide.projection = CAMERA_ORTHOGRAPHIC;
            BeginTextureMode(shadowWide);
            ClearBackground(WHITE);
            BeginMode3D(lightCamWide);
            lightVPWide = MatrixMultiply(rlGetMatrixModelview(), rlGetMatrixProjection());
            DrawStageSet(true);
            for (int p = 0; p < 2; p++) if (models[p].ok && fx.RagdollActive(p)) DrawSkinned(fx, p, true);
            EndMode3D();
            EndTextureMode();
        } else lightVPWide = MatrixIdentity();
    }

    // 2. everything in linear HDR: sky dome, then the ray-traced world
    int w = GetScreenWidth(), h = GetScreenHeight();
    EnsureTargets(w, h);
    DrawClouds();
    BeginTextureMode(hdr);
    ClearBackground(BLACK);
    DrawSky();
    // two depth ranges: the mountains and cloud kilometres away first, then (depth cleared) the stage itself
    static int stageDbg = [] { char* v = nullptr; size_t n = 0; int r = 0; if (_dupenv_s(&v, &n, "IC_STAGEDBG") == 0 && v) { r = atoi(v); free(v); } return r; }();
    bool split = (stageDbg & 32) == 0;   // far landscape in its own depth range (32 = off, for testing)
    if ((stage == Stage::Temple || stage == Stage::Cliff) && split) {
        rlSetClipPlanes(40.0, 40000.0);
        BeginMode3D(cam);
        SetupLights(0);
        DrawFarScenery();
        EndMode3D();
        rlDrawRenderBatchActive();
        glClear(0x00000100);   // GL_DEPTH_BUFFER_BIT
    }
    // the near stage: 5 cm to 6 km (the sea and the ships out to the horizon)
    rlSetClipPlanes(split ? 0.05 : 0.3, split ? 6000.0 : 40000.0);
    BeginMode3D(cam);
    SetupLights(false);
    if (!split && !(stageDbg & 8)) DrawFarScenery();
    SetupLights(0);
    DrawWorld(s, fx, looks, false);
    DrawStageSet(false);
    SetupLights(0);
    DrawBlood(fx);
    if (stage == Stage::Beach) { DrawOcean(); DrawSeaSpray(); }
    SetupLights(0);
    DrawWater(fx);
    // particles: flames and sparks are light sources (bright enough to bloom); dust is lit by the scene
    BeginBlendMode(BLEND_ADDITIVE);
    Glow(3.5f);
    for (auto& p : parts) {
        if (p.grav >= 0 && p.c.r != 255) continue;
        float t = 1 - p.life / p.max;
        Color c = p.c; c.a = (unsigned char)(c.a * t);
        DrawBillboard(cam, softDot, p.p, (p.size * t + 0.004f) * 2.2f, c);   // soft glowing flame and spark sprites
    }
    EndShaderMode();
    EndBlendMode();
    Glow(particleLight);
    for (auto& p : parts) {
        if (!(p.grav >= 0 && p.c.r != 255)) continue;
        float t = 1 - p.life / p.max;
        Color c = p.c; c.a = (unsigned char)(c.a * t * 0.8f);
        DrawBillboard(cam, softDot, p.p, p.size * (2.0f + 2.5f * (1 - t)), c);   // dust puffs spread out as they settle
    }
    EndShaderMode();
    DrawWeather(fx);
    EndMode3D();
    EndTextureMode();
    rlSetClipPlanes(0.01, 1000.0);

    // 3. bloom, torch glow in the air, tone mapping, grading, anti-aliasing -> screen
    PostProcess();
    if (lightning > 0) DrawRectangle(0, 0, w, h, { 200, 210, 255, (unsigned char)(lightning * 300 > 200 ? 200 : lightning * 300) });
    if (flash > 0) DrawRectangle(0, 0, w, h, { 255, 245, 230, (unsigned char)(flash * 40) });
    (void)demo;
}

// ------------------------------------------------------------------------------------------ HUD
void View::Text(const std::string& t, float x, float y, float size, Color c, float align, bool shadowOn) {
    float u = UiScale(), sz = size * u;
    Vector2 m = MeasureTextEx(font, t.c_str(), sz, sz * 0.02f);
    float px = x - m.x * align;
    if (shadowOn) DrawTextEx(font, t.c_str(), { px + 2 * u, y + 2 * u }, sz, sz * 0.02f, { 0, 0, 0, (unsigned char)(c.a * 0.7f) });
    DrawTextEx(font, t.c_str(), { px, y }, sz, sz * 0.02f, c);
}

void View::DrawHud(const MatchState& s, const FightFx& fx, const Look looks[2], bool vsCpu) {
    int w = GetScreenWidth();
    float u = UiScale();
    float barW = w * 0.36f, barH = 34 * u, top = 40 * u;
    for (int p = 0; p < 2; p++) {
        float x = p == 0 ? 60 * u : w - 60 * u - barW;
        float hp = (float)s.p[p].health / Sim::MaxHealth;
        DrawRectangle((int)x - 3, (int)top - 3, (int)barW + 6, (int)barH + 6, { 0, 0, 0, 200 });
        DrawRectangle((int)x, (int)top, (int)barW, (int)barH, { 50, 10, 10, 255 });
        float sh = std::clamp(shownHealth[p], 0.0f, 1.0f);
        if (p == 0) { DrawRectangle((int)x, (int)top, (int)(barW * sh), (int)barH, { 240, 200, 80, 255 }); DrawRectangleGradientH((int)x, (int)top, (int)(barW * hp), (int)barH, { 200, 30, 30, 255 }, { 240, 70, 50, 255 }); }
        else { DrawRectangle((int)(x + barW * (1 - sh)), (int)top, (int)(barW * sh), (int)barH, { 240, 200, 80, 255 }); DrawRectangleGradientH((int)(x + barW * (1 - hp)), (int)top, (int)(barW * hp), (int)barH, { 240, 70, 50, 255 }, { 200, 30, 30, 255 }); }
        std::string name = looks[p].name;
        if (vsCpu && p == 1) name += "  (CPU)";
        Text(name, p == 0 ? x : x + barW, top + barH + 8 * u, 34, WHITE, p == 0 ? 0.0f : 1.0f);
        for (int k = 0; k < s.p[p].wins; k++) {
            float cx = p == 0 ? x + barW - 18 * u - k * 30 * u : x + 18 * u + k * 30 * u;
            DrawCircle((int)cx, (int)(top + barH + 26 * u), 10 * u, { 255, 210, 80, 255 });
        }
        if (comboTime[p] > 0 && comboHits[p] >= 2)
            Text(std::to_string(comboHits[p]) + " HITS", p == 0 ? 60 * u : w - 60 * u, 240 * u, 64, { 255, 220, 120, (unsigned char)(255 * std::min(1.0f, comboTime[p])) }, p == 0 ? 0.0f : 1.0f);
        if (injuryTime[p] > 0)
            Text(injuryText[p], p == 0 ? x : x + barW, top + barH + 56 * u, 30, { 255, 90, 80, (unsigned char)(255 * std::min(1.0f, injuryTime[p])) }, p == 0 ? 0.0f : 1.0f);
    }
    if (!training) {
        int secs = (s.timer + Sim::FPS - 1) / Sim::FPS;
        Text(std::to_string(secs), w / 2.0f, top - 8 * u, 64, WHITE, 0.5f);
    }
    if (annMax > 0 && annTime < annMax && !annText.empty()) {
        float t = annTime / annMax;
        float scale = 1.0f + 0.25f * std::max(0.0f, 1 - annTime * 6);
        unsigned char a = (unsigned char)(255 * std::min(1.0f, (annMax - annTime) * 3));
        Text(annText, w / 2.0f, GetScreenHeight() * 0.36f, 150 * scale, { annColor.r, annColor.g, annColor.b, a }, 0.5f);
        if (!annSub.empty()) Text(annSub, w / 2.0f, GetScreenHeight() * 0.36f + 170 * u, 54, { 255, 255, 255, a }, 0.5f);
        (void)t;
    }
    if (training && !trainingInfo.empty()) Text(trainingInfo, w / 2.0f, GetScreenHeight() - 60 * u, 26, { 220, 230, 240, 220 }, 0.5f);
    (void)fx;
}

} // namespace ic
