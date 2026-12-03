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

// the screen's pixels, which the settings take for the display's: the frame is drawn into it as into a window
constexpr uint32_t kScreenWidth = 1920;
constexpr uint32_t kScreenHeight = 1080;

// vulkan thread, in this order as the backend starts: OpenXR's instance and system first, then Vulkan's through it
bool CreateInstance(const VkInstanceCreateInfo& ci, VkInstance& out);
VkPhysicalDevice PhysicalDevice(VkInstance instance);
bool CreateDevice(VkPhysicalDevice pd, const VkDeviceCreateInfo& ci, VkDevice& out);
// the session, the controllers' actions and the screen's swapchain, on the queue family the device was made with
bool StartSession(VkInstance instance, VkPhysicalDevice pd, VkDevice dev, uint32_t queue_family);

// the screen's swapchain: its images are viewed with ScreenFormat, its colours written as they are shown
VkFormat ScreenFormat();
uint32_t ScreenImageCount();
VkImage ScreenImage(uint32_t i);

// vulkan thread, each present. BeginFrame: true with an image to draw the frame into; false when the headset takes
// no picture now (no session running, or not visible). EndFrame follows either way, once the frame's commands are
// submitted to the queue
bool BeginFrame(uint32_t& image);
void EndFrame();

// game thread: the Touch controllers onto port 0's pad, and its rumble onto their haptics
void Merge(int port, input::Pad& p);
void Rumble(int port, uint16_t left, uint16_t right);

}  // namespace xr
