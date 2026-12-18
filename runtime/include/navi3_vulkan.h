#ifndef NAVI3_VULKAN_H
#define NAVI3_VULKAN_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Creates a Vulkan 1.1 instance and an AMD logical device via the installed Vulkan loader.
 * Returns NULL unless an AMD physical device and graphics queue are available. */
void *navi3_vk_device_create(uint32_t amd_device_index);
void navi3_vk_device_destroy(void *handle);
size_t navi3_vk_device_name(void *handle, uint8_t *out, size_t capacity);
void *navi3_vk_device_raw(void *handle);
void *navi3_vk_queue_raw(void *handle);
#ifdef __cplusplus
}
#endif
#endif
