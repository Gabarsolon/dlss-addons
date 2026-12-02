# AC Syndicate DLSS v1.1.1 - RenoDX HDR compatibility

With RenoDX HDR and FXAA, packed geometry normals could decode incorrectly,
corrupting faces and building surfaces. DLSS SR could also hide the HUD and
clip HDR values. This update corrects the normal reads and preserves float HDR
through DLSS, sharpening and HUD composition.

Install this update to **our DLSS add-on**. Keep the original
`renodx-anvilnext2.addon64` from Voosh's RenoDX AnvilNext 2 20250615 release;
its binary is unchanged and is not included in this package. Keep AA on FXAA.
HDR users should leave the DLSS add-on enabled initially; after initialization,
F8 comparison retains the normal-buffer correction.

The user confirmed the HUD returns and faces/buildings look correct in evening
and daylight gameplay. All 14 HLSL programs compile; development and single-file
builds pass. HDR native DLAA, menus, video processing, other builds/GPUs and the
cost of the compatibility pass need broader testing. Existing exposure,
ghosting and shader-coverage limitations remain. Steam executable preset
detection and the separately reported NGX startup failure are not changed.

The ZIP includes the standalone add-on and the existing optional NVIDIA VSR
runtime with its notices. Obtain nvngx_dlss.dll separately. See INSTALL.txt.
