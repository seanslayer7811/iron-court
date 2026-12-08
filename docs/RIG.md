# Iron Court: character rig and body

## What is built and tested (game\FightFx, game\Anatomy, assets\anatomy)

**Skeleton (`assets\anatomy\rig.txt`)**
- Joint centres were measured on a real human skeleton (BodyParts3D CT and MRI reconstruction), scaled to 1.78 m:
  - hip: femoral head, 0.92 m
  - knee: 0.47 m
  - ankle: 0.07 m
  - shoulder: humeral head, 1.45 m
  - elbow: 1.16 m
  - wrist: 0.92 m
  - spine: lumbar and thoracic
  - neck
  - head pivot: atlas, 1.61 m

**Physical body (Jolt Physics)**
- 12 rigid parts with real segment masses for an 80 kg fighter.
- Knees and elbows are hinges with real ranges (they only bend one way).
- Hips, shoulders, spine and neck are swing-twist joints with anatomical cones.

**Muscles**
Every joint has a motor with a peak torque, stiffness and damping at human scale:

| Joint | Peak torque |
|---|---|
| Waist | 300 N m |
| Neck | 60 N m |
| Knee | 300 N m |
| Elbow | 70 N m |

**Active ragdoll**
- A living fighter is fully physical. The pelvis follows the fight engine exactly; the muscles hold the stance (guard, crouch, punches, kicks).
- A hit applies its real impulse at the contact point: a hard straight snaps the head back about 19 cm, then the neck returns it to stance.
- On a knockout or knockdown the muscles let go and the body falls under physics. Getting up re-anchors the pelvis.

**Internals (`assets\anatomy\meshes`, `collision.txt`, `anatomy.txt`)**
- 76 real anatomical parts, including:
  - brain, eyes, skull and face bones, jaw
  - all 24 ribs, sternum, clavicles, spine, pelvis, limb bones
  - heart, lungs, liver, spleen, kidneys, stomach, pancreas, intestines, bladder, diaphragm
  - aorta and venae cavae, trachea, oesophagus
  - skin
- Positions check out: the liver is on the right, the heart left of centre, the kidneys toward the back, and the nose bone 10 cm forward.
- Volumes check out: brain 1.35 L, liver 1.9 L.

**Injury model**
- Each blow is traced into the body as a bundle of rays the width of the fist or shin, against the real meshes.
- Soft tissue spreads the force with depth, intact bones shield what lies behind them, and the head and limbs give way.
- Each bone and organ is tested against published impact tolerances. Results:
  - a solid jab can break the nose (650 N)
  - a hard straight can fracture the upper jaw
  - a roundhouse to the side bruises the liver
  - head acceleration drives the concussion risk (about 50 % at 85 g)
- Broken noses and jaws and bruised lungs put blood in the mouth.
- Liver, spleen and kidney lacerations cause internal bleeding.

## Production rig for the final character models (next milestone)

**Skin mesh**
- A MakeHuman base (CC0) refined to the BodyParts3D skin surface.
- 4K–8K skin maps: albedo, normal, roughness, subsurface (cavity and micro-detail).

**Deformation skeleton**
- About 160 bones, layered on the 12-part physics body:
  - root, pelvis, spine ×3, neck ×2, head
  - clavicles, upper arm + twist ×2, forearm + twist ×2, hand, 15 finger bones per hand
  - thigh + twist ×2, calf + twist ×2, foot, ball, toes
  - jaw, tongue ×3, eyes, eyelids ×4, brows and cheeks (face)
- Twist bones stop the candy-wrapper collapse at the wrists and thighs.

**Corrective shapes**
- Pose-space correctives at the elbows, knees, shoulders, hips and neck: muscle bulge, skin folds, joint volume.

**Face**
- 52 expression shapes (ARKit standard) for pain, effort and shouting.
- Swelling shapes driven by `DamageModel::swelling` and eye injuries.

**Secondary motion**
- Physics-driven jiggle on cheeks, belly, chest and thighs, which shakes on impact.

**Internals**
- Each anatomy mesh is skinned to the nearest deformation bones, so organs move with the body.
- They are hidden normally and revealed by X-ray views and open wounds.

**Damage shading**
Per-region masks drive the skin shader:
- bruise colour by age (red, then purple, then yellow-green)
- cuts
- blood cover, which runs downhill over the skin
- pale skin from internal bleeding

**Animation**
- CC0 motion capture retargeted to the deformation skeleton.
- The active ragdoll's motors track the animation pose instead of the simple poses in `FightFx::DrivePose`. Blending is physics-based, so every hit lands differently.

## Realistic fighters (built and running, Alpha 1.3)

`tools\build_fighters.py` builds `assets\fighters\<name>\model.icfm` from MakeHuman data (all CC0; sources in
`assets_src\makehuman`: base mesh, 163-bone default skeleton and weights, macro targets, system asset pack):

1. **Body.** MakeHuman's macro targets (gender, age, muscle, weight, ethnic mix). Kaito is a man of about 32 and Vex a woman of about 30. Both are synthetic: MakeHuman faces and bodies are blends of averaged targets, not scans of real people. The skins are the generic system skins.
2. **Skeleton and weights.** MakeHuman's 163 bones are built from the joint vertex groups, with the shipped skin weights.
3. **Fists.** The finger bones are curled toward the palm (proximal 80°, middle 95°, distal 65°, thumb tucked) by linear blend skinning.
4. **Retarget onto the physics rig.** Every bone is moved, turned and stretched along its own axis, so girth is unchanged, until its joints land on `rig.txt`:
   - limbs follow the shoulder-elbow-wrist and hip-knee-ankle chains;
   - hands ride rigidly on the forearm;
   - feet stay flat;
   - the neck stretches;
   - the head and face are moved rigidly. Squashing them by height closes the eyes.
   The mesh's rest pose is therefore exactly the ragdoll's rest pose.
5. **Smoothing.** One Catmull-Clark subdivision (about 53,000 positions, 107,000 body triangles), with face-varying UVs.
6. **Per vertex.**
   - The top 4 of the 12 ragdoll bodies, with weights.
   - Clothing masks: shorts, a sports top, hand wraps. The fabric is real geometry: the skin under it is smoothed, then offset 4 mm.
   - Body region, for damage tinting.
   - **Dominant ragdoll body, in vertex alpha, for dismemberment.**
7. **Proxies.** Hair, eyebrows, eyelashes and eyes are fitted from MakeHuman `.mhclo` proxies and skinned the same way. The eyes borrow the nearest body vertex's weights.

In game (`app\View.cpp`, `DrawSkinned`), each ragdoll body's matrix is `body world × mirror(facing) × translate(-rest centre)`. The vertex shader blends four of them. A fighter built facing left is a mirror image, matching the physics.

### Dismemberment (planned; the data is in place)

- **Cut.** A severed part is every vertex whose dominant body (vertex alpha × 11) is that limb. Its triangles are split along the joint boundary, where the weights cross 0.5.
- **Physics.** Remove the joint constraint between the two ragdoll bodies. The limb becomes its own dynamic body with its existing mass, inertia and capsule.
- **Cap.** The wound face is capped using the cross-section of the real anatomy at that height: the bone mesh (humerus, femur and so on) and muscle from BodyParts3D in `assets\anatomy`. The cap is textured as tissue.
- **Blood.** The `FightFx` blood system spawns arterial spurts from the stump, using the existing droplet and decal physics.
- **Gameplay.** The Sim is not involved: dismemberment is presentation only, so rollback still works.
