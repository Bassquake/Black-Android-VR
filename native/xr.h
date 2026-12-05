#pragma once
// The headset in the quest flavor (xr.cpp): OpenXR makes the Vulkan instance and device, takes each finished frame
// as a screen standing in the room, and reads the Touch controllers as the pad. Without BLACK_VR (the android flavor)
// the calls are stubs and kEnabled is false, so the window path is all that runs.
#include <vulkan/vulkan.h>

#include <cstdint>

namespace input {
struct Pad;
}

namespace xr {

#ifdef BLACK_VR
constexpr bool kEnabled = true;
#else
constexpr bool kEnabled = false;
#endif

// the screen's pixels: menus, pauses and films are drawn into it as into a window, a screen standing in the room
constexpr uint32_t kScreenWidth = 1920;
constexpr uint32_t kScreenHeight = 1080;

// what the game renders for: an eye's image as the headset recommends it (Quest 2's until the session says)
void RenderSize(uint32_t& w, uint32_t& h);

// vulkan thread, in this order as the backend starts: OpenXR's instance and system first, then Vulkan's through it
bool CreateInstance(const VkInstanceCreateInfo& ci, VkInstance& out);
VkPhysicalDevice PhysicalDevice(VkInstance instance);
bool CreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo& ci, VkDevice& out);
// the session, the controllers' actions and the screen's swapchain, on the queue family the device was made with
bool StartSession(VkInstance instance, VkPhysicalDevice pd, VkDevice dev, uint32_t queue_family);

// the swapchains, all viewed with ScreenFormat, their colours written as they are shown: the screen's, and in play
// each eye's (eye 0 left, 1 right)
VkFormat ScreenFormat();
uint32_t ScreenImageCount();
VkImage ScreenImage(uint32_t i);
VkExtent2D EyeExtent();
// the eye images' size as the headset recommends it, and the percent of it this run made them (HEADSET RESOLUTION,
// game::Options::headset_resolution, taken as the session starts)
constexpr uint32_t kHeadsetPercentMin = 50;
constexpr uint32_t kHeadsetPercentMax = 200;
void EyeSizes(uint32_t& recommended_w, uint32_t& recommended_h, uint32_t& percent);
uint32_t EyeImageCount(int eye);
VkImage EyeImage(int eye, uint32_t i);

// Stereo while in play, alternate eyes: each frame of the game draws one eye, the next frame the other, with that
// eye's pose and field of view put in place of the game camera's. The compositor shows both, each moved from the
// pose it was drawn with to where the head is.
//
// vulkan thread, each present. BeginFrame: what to draw the finished frame into; its kind
// is kNone when the headset takes no picture now (no session running, not visible). EndFrame follows either way,
// once the frame's commands are on the queue, and readies the next frame's eye
struct Frame {
    enum Kind { kNone, kScreen, kEye } kind = kNone;
    int eye = 0;         // kEye: which
    uint32_t image = 0;  // in the screen's or that eye's swapchain
};
Frame BeginFrame();
void EndFrame();

// vulkan thread, while the frame's draws run: true while this frame draws an eye. EyeCamera: for a draw with the
// game's perspective projection (Direct3D row vectors, clip = p * world * view * projection), the eye's change to
// the camera (view' = view * eye) and its projection with the game's near and far; false for any other projection
bool StereoFrame();
bool EyeCamera(const float* projection, float eye[16], float eye_projection[16]);
// the aim's zoom in the headset: game thread, the game's (1 from the hip, its sights' or scope's aimed in), of which
// the eyes take a share (EyeZoom, any thread: 1 none); EyeCamera's projection narrows by it, the gun's draws undo it
void SetAimZoom(float game_zoom);
float EyeZoom();
// the eye's field of view as tangents (left and down negative), for what is shown at infinity ahead: the HUD
bool EyeTangents(float& left, float& right, float& up, float& down);
// the HUD's panel at infinity ahead: kHudTan wide each side (about 48 degrees across), the game's 4:3
constexpr float kHudTan = 0.45f;

// any thread: in play, where the game is seen in stereo; the menu, pause and films are on the screen
bool InPlay();

// Aim. Game thread: the head's yaw (left positive) and pitch (down positive) in degrees, as the game's player
// controller takes them for its camera, where the head will be as the frame is seen (the right hand is located with
// it, for HandDirection and GunWorld); false out of play. Render thread, in order with the frame's draws
// (gpu::RecordHead): the yaw and pitch that frame's game camera was made with, so the eyes and the gun are drawn
// relative to it; on false the eyes take the whole head pose
bool Aim(float& yaw, float& pitch);
void DrawnHead(bool on, float yaw, float pitch);
// render thread, in order with the draws (gpu::RecordGun): the first person models (gun, arms, muzzle) are drawn.
// GunMatrix: for them, in the game camera's space (Direct3D row vectors), from where the game holds the gun to the
// hand; false for any other draw
void GunPass(bool on);
bool GunMatrix(bool left_handed, float g[16]);
// game thread, any time: how much further back (metres) the hand holds the gun in hand than a pistol's grip, the long
// guns being held further out by the game; GunMatrix, GunWorld and HandCamera all take it
void SetGunBack(float metres);
// game thread, any time: the gun in hand turned about its grip (degrees: pitch up, yaw right, roll), for a gun whose
// pose at rest the game holds at a slant, to lie along the controller; GunMatrix, GunWorld and HandCamera take it
void SetGunTurn(float pitch, float yaw, float roll);
// game thread: how much of that turn is taken (0 to 1): the slant is the idle's (FP_<weapon>_S_001) alone, the other
// clips (fire, reload) hold the gun straight
void SetGunRest(float share);
bool GunTurned();  // any thread: the gun in hand has a turn (SetGunTurn)
// game thread: the gun in hand that much further right on the hand (metres), past every gun's kGunSide
void SetGunSide(float metres);
// game thread: the gun in hand has a launcher under it, which the right grip's tap fires (the left trigger)
void SetGripFires(bool on);
// the gun in hand can be held two-handed (the other hand's grip points it); not the pistols and the MAC-10
void SetTwoHanded(bool on);
// game thread: the yaw and pitch (degrees, the controller's) the camera took from Aim; then GunWorld, for the
// game's view matrix, the world's change (row vectors) that moves what the game puts at its gun (muzzle flash,
// tracers) onto the hand as the renderer draws the gun
void AimUsed(float yaw, float pitch);
bool GunWorld(const float* view, float w[16]);
// game thread: the same move in the game camera's own space (row vectors), from the gun at rest to the hand
bool HandCamera(float g[16]);
// render thread, in order with the draws: axes (right, up, ahead) in the game camera's space, Direct3D's, of the right
// hand and of the body (the tracking space, the camera's turn less the head's) as the frame's camera sees them
bool DrawnBases(float hand[3][3], float body[3][3]);
// game thread, where shots go: the right hand's yaw and pitch as Aim gives the head's, and its axes (right, up,
// ahead) in the game camera's space, Direct3D's
bool HandAngles(float& yaw, float& pitch);
bool HandBasis(float rows[3][3]);
// the hand's axes in the head's space (as HandBasis): where it points on the HUD's panel, which the head carries
bool HandOnHead(float rows[3][3]);
// game thread: the snap turns (degrees, left positive) the right stick made since the last call
float TakeSnap();
// any thread: the Touch controllers as a pad, for the settings panel (both thumbsticks clicked opens it); false
// while the headset has no focus
bool UiPad(input::Pad& out);

// game thread: the Touch controllers onto port 0's pad, and its rumble onto their haptics
void Merge(int port, input::Pad& p);
void Rumble(int port, uint16_t left, uint16_t right);

}  // namespace xr
