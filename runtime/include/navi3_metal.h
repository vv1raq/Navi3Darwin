#ifndef NAVI3_METAL_H
#define NAVI3_METAL_H

#include <stddef.h>
#include <stdint.h>

#include "navi3_vulkan.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NAVI3_MAX_COLOR_ATTACHMENTS 8

/* Stage codes used by the command encoder bridge. */
#define NAVI3_STAGE_VERTEX   0u
#define NAVI3_STAGE_FRAGMENT 1u
#define NAVI3_STAGE_COMPUTE  2u

/* Return the message for the last failed call on the calling thread. */
const char *navi3_last_error(void);
void navi3_set_last_error(const char *msg);

/* Release device-owned caches (render passes). Call before destroying the
 * Vulkan device after all queues/resources have been released. */
void navi3_device_cleanup(void *vk_device);
/* Wait for all GPU work on the Vulkan device to complete. */
int navi3_device_wait_idle(void *vk_device);

/* ---- queue / command buffers ---- */

void *navi3_queue_create(void *vk_device);
void navi3_queue_destroy(void *queue);

void *navi3_cmdbuf_create(void *queue);
int   navi3_cmdbuf_commit(void *cmdbuf);
void  navi3_cmdbuf_destroy(void *cmdbuf);

/* ---- buffers ---- */

void     *navi3_buffer_create(void *vk_device, uint64_t length, uint32_t options);
void      navi3_buffer_destroy(void *buffer);
void     *navi3_buffer_contents(void *buffer);
uint64_t  navi3_buffer_length(void *buffer);
uint32_t  navi3_buffer_host_visible(void *buffer);

/* ---- textures ---- */

typedef struct Navi3TextureDesc {
    uint32_t texture_type;
    uint32_t pixel_format;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t mipmap_level_count;
    uint32_t sample_count;
    uint32_t array_length;
    uint32_t usage;
    uint32_t storage_mode;
    uint32_t swizzle_r;
    uint32_t swizzle_g;
    uint32_t swizzle_b;
    uint32_t swizzle_a;
} Navi3TextureDesc;

void *navi3_texture_create(void *vk_device, const Navi3TextureDesc *desc);
/// Create a texture whose VkImage is imported from an IOSurface (zero-copy).
/// Returns NULL when IOSurface import is unavailable; caller may fall back.
void *navi3_texture_create_from_iosurface(void *vk_device, const Navi3TextureDesc *desc,
                                          void *iosurface, uint32_t plane);
uint32_t navi3_texture_is_iosurface_backed(void *texture);
void  navi3_texture_destroy(void *texture);
void *navi3_texture_create_view(void *texture, uint32_t pixel_format, uint32_t texture_type,
                                uint32_t base_mip, uint32_t mip_count,
                                uint32_t base_layer, uint32_t layer_count,
                                uint32_t swizzle_r, uint32_t swizzle_g,
                                uint32_t swizzle_b, uint32_t swizzle_a);
uint32_t navi3_texture_format(void *texture);
uint32_t navi3_texture_width(void *texture);
uint32_t navi3_texture_height(void *texture);
uint32_t navi3_texture_depth(void *texture);
uint32_t navi3_texture_mip_count(void *texture);
uint32_t navi3_texture_array_length(void *texture);
uint32_t navi3_texture_sample_count(void *texture);
int navi3_texture_replace_region(void *vk_device, void *texture,
                                 uint32_t x, uint32_t y, uint32_t z,
                                 uint32_t width, uint32_t height, uint32_t depth,
                                 uint32_t mip_level, uint32_t slice,
                                 const void *bytes, uint64_t bytes_per_row,
                                 uint64_t bytes_per_image);
int navi3_texture_get_bytes(void *vk_device, void *texture,
                            uint32_t x, uint32_t y, uint32_t z,
                            uint32_t width, uint32_t height, uint32_t depth,
                            uint32_t mip_level, uint32_t slice,
                            void *out, uint64_t bytes_per_row,
                            uint64_t bytes_per_image);

/* ---- samplers ---- */

typedef struct Navi3SamplerDesc {
    uint32_t min_filter;
    uint32_t mag_filter;
    uint32_t mip_filter;
    uint32_t s_address;
    uint32_t t_address;
    uint32_t r_address;
    uint32_t border_color;
    uint32_t normalized_coordinates;
    float    lod_min_clamp;
    float    lod_max_clamp;
    uint32_t max_anisotropy;
    uint32_t compare_function;
    uint32_t compare_enabled;
    uint32_t support_argument_buffers;
} Navi3SamplerDesc;

void *navi3_sampler_create(void *vk_device, const Navi3SamplerDesc *desc);
void  navi3_sampler_destroy(void *sampler);

/* ---- depth/stencil state ---- */

typedef struct Navi3StencilDesc {
    uint32_t compare_function;
    uint32_t stencil_failure_operation;
    uint32_t depth_failure_operation;
    uint32_t depth_stencil_pass_operation;
    uint32_t read_mask;
    uint32_t write_mask;
} Navi3StencilDesc;

typedef struct Navi3DepthStencilDesc {
    uint32_t depth_compare_function;
    uint32_t depth_write_enabled;
    uint32_t stencil_enabled;
    uint32_t pad;
    Navi3StencilDesc front;
    Navi3StencilDesc back;
} Navi3DepthStencilDesc;

void *navi3_depth_stencil_create(void *vk_device, const Navi3DepthStencilDesc *desc);
void  navi3_depth_stencil_destroy(void *state);

/* ---- heap / residency ---- */

void    *navi3_heap_create(void *vk_device, uint64_t size, uint32_t storage_mode);
void     navi3_heap_destroy(void *heap);
uint64_t navi3_heap_size(void *heap);
uint64_t navi3_heap_used(void *heap);
uint64_t navi3_heap_alloc(void *heap, uint64_t size, uint64_t align);

void *navi3_residency_set_create(void *vk_device);
void  navi3_residency_set_destroy(void *set);
void  navi3_residency_set_add(void *set, void *allocation);
void  navi3_residency_set_remove(void *set, void *allocation);
void  navi3_residency_set_commit(void *set);
void  navi3_residency_set_request(void *set);
void  navi3_residency_set_end(void *set);

/* ---- shader libraries ---- */

void     *navi3_library_compile(const char *source, size_t length, char *errbuf, size_t errcap);
void     *navi3_library_load_binary(const uint8_t *data, size_t length, char *errbuf, size_t errcap);
void      navi3_library_destroy(void *library);
uint32_t  navi3_library_function_count(void *library);
void     *navi3_library_function_at(void *library, uint32_t index);
void     *navi3_library_function_named(void *library, const char *name);
const char *navi3_function_name(void *function);
uint32_t  navi3_function_stage(void *function);
uint32_t  navi3_function_binding_count(void *function);
uint32_t navi3_function_argument_kind(void *function, uint32_t parent, uint32_t slot);
void navi3_buffer_set_argument(void *buffer, uint64_t byte_offset, uint32_t kind, void *resource, uint64_t offset);

/* ---- pipelines ---- */

typedef struct Navi3ColorAttachmentDesc {
    uint32_t pixel_format;
    uint32_t write_mask;
    uint32_t blending_enabled;
    uint32_t source_rgb;
    uint32_t destination_rgb;
    uint32_t rgb_operation;
    uint32_t source_alpha;
    uint32_t destination_alpha;
    uint32_t alpha_operation;
} Navi3ColorAttachmentDesc;

typedef struct Navi3VertexBindingDesc {
    uint32_t index;
    uint32_t stride;
    uint32_t step_function;
    uint32_t pad;
} Navi3VertexBindingDesc;

typedef struct Navi3VertexAttributeDesc {
    uint32_t location;
    uint32_t binding;
    uint32_t offset;
    uint32_t format;
} Navi3VertexAttributeDesc;

typedef struct Navi3RenderPipelineDesc {
    void *vertex_function;
    void *fragment_function;
    uint32_t color_count;
    uint32_t pad;
    const Navi3ColorAttachmentDesc *colors;
    uint32_t depth_format;
    uint32_t stencil_format;
    uint32_t sample_count;
    uint32_t raster_sample_count;
    uint32_t alpha_to_coverage;
    uint32_t alpha_to_one;
    uint32_t rasterization_enabled;
    uint32_t input_primitive_topology;
    const Navi3VertexBindingDesc *vertex_bindings;
    uint32_t vertex_binding_count;
    uint32_t pad2;
    const Navi3VertexAttributeDesc *vertex_attributes;
    uint32_t vertex_attribute_count;
    uint32_t support_indirect_command_buffers;
} Navi3RenderPipelineDesc;

void *navi3_render_pipeline_create(void *vk_device, const Navi3RenderPipelineDesc *desc,
                                   char *errbuf, size_t errcap);
void  navi3_render_pipeline_destroy(void *pipeline);

void *navi3_compute_pipeline_create(void *vk_device, void *function,
                                    char *errbuf, size_t errcap);
void  navi3_compute_pipeline_destroy(void *pipeline);
void  navi3_compute_pipeline_workgroup_size(void *pipeline, uint32_t out_size[3]);
uint32_t navi3_compute_pipeline_max_threads(void *pipeline);

/* ---- command recording ---- */

typedef struct Navi3RenderAttachmentDesc {
    void *texture;
    uint32_t load_action;   /* 0 = don't care, 1 = clear, 2 = load */
    uint32_t store_action;  /* 0 = don't care, 1 = store */
    double clear_r;
    double clear_g;
    double clear_b;
    double clear_a;
} Navi3RenderAttachmentDesc;

typedef struct Navi3RenderPassDesc {
    Navi3RenderAttachmentDesc colors[NAVI3_MAX_COLOR_ATTACHMENTS];
    uint32_t color_count;
    uint32_t has_depth;
    uint32_t has_stencil;
    void *depth_texture;
    void *stencil_texture;
    uint32_t depth_load_action;
    uint32_t depth_store_action;
    uint32_t stencil_load_action;
    uint32_t stencil_store_action;
    float    clear_depth;
    uint32_t clear_stencil;
    uint32_t width;
    uint32_t height;
    uint32_t layers;
} Navi3RenderPassDesc;

void navi3_cmd_begin_render_pass(void *cmdbuf, const Navi3RenderPassDesc *desc);
void navi3_cmd_end_encoding(void *cmdbuf);
void navi3_cmd_set_render_pipeline(void *cmdbuf, void *pipeline);
void navi3_cmd_set_depth_stencil(void *cmdbuf, void *state);
void navi3_cmd_set_cull_mode(void *cmdbuf, uint32_t mode);
void navi3_cmd_set_winding(void *cmdbuf, uint32_t winding);
void navi3_cmd_set_triangle_fill_mode(void *cmdbuf, uint32_t mode);
void navi3_cmd_set_depth_clip_mode(void *cmdbuf, uint32_t mode);
void navi3_cmd_set_viewport(void *cmdbuf, float x, float y, float w, float h,
                            float znear, float zfar);
void navi3_cmd_set_scissor(void *cmdbuf, int32_t x, int32_t y, uint32_t w, uint32_t h);
void navi3_cmd_set_depth_bias(void *cmdbuf, float constant, float slope_scale, float clamp);
void navi3_cmd_set_blend_color(void *cmdbuf, float r, float g, float b, float a);
void navi3_cmd_set_stencil_reference(void *cmdbuf, uint32_t value);
void navi3_cmd_bind_buffer(void *cmdbuf, uint32_t stage, uint32_t index,
                           void *buffer, uint64_t offset);
void navi3_cmd_bind_texture(void *cmdbuf, uint32_t stage, uint32_t index, void *texture);
void navi3_cmd_bind_sampler(void *cmdbuf, uint32_t stage, uint32_t index, void *sampler);
void navi3_cmd_bind_argument_buffer(void *cmdbuf, uint32_t stage, uint32_t index, void *buffer, uint64_t offset);
void navi3_cmd_draw(void *cmdbuf, uint32_t primitive, uint32_t vertex_start,
                    uint32_t vertex_count, uint32_t instance_count, uint32_t base_instance);
void navi3_cmd_draw_indexed(void *cmdbuf, uint32_t primitive, uint32_t index_count,
                            uint32_t index_type, void *index_buffer, uint64_t index_offset,
                            int32_t vertex_start, uint32_t instance_count,
                            uint32_t base_instance);

void navi3_cmd_begin_compute(void *cmdbuf);
void navi3_cmd_set_compute_pipeline(void *cmdbuf, void *pipeline);
void navi3_cmd_set_threadgroup_memory(void *cmdbuf, uint64_t index, uint64_t length);
void navi3_cmd_dispatch(void *cmdbuf, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z,
                        uint32_t local_x, uint32_t local_y, uint32_t local_z);
void navi3_cmd_draw_indirect(void *cmdbuf, void *buffer, uint64_t offset, uint32_t draw_count, uint32_t stride);
void navi3_cmd_draw_indexed_indirect(void *cmdbuf, void *buffer, uint64_t offset, uint32_t draw_count, uint32_t stride,
                                     void *index_buffer, uint32_t index_type);
void navi3_cmd_compute_barrier(void *cmdbuf);
void navi3_cmd_dispatch_indirect_local(void *cmdbuf, void *buffer, uint64_t offset, uint32_t x, uint32_t y, uint32_t z);
void navi3_cmd_dispatch_indirect(void *cmdbuf, void *buffer, uint64_t offset);

void navi3_cmd_begin_blit(void *cmdbuf);
void navi3_cmd_copy_buffer(void *cmdbuf, void *src, uint64_t src_offset,
                           void *dst, uint64_t dst_offset, uint64_t size);
void navi3_cmd_fill_buffer(void *cmdbuf, void *dst, uint64_t offset,
                           uint64_t size, uint32_t value);
void navi3_cmd_copy_texture(void *cmdbuf, void *src, uint32_t src_slice, uint32_t src_level,
                            uint32_t src_x, uint32_t src_y, uint32_t src_z,
                            uint32_t width, uint32_t height, uint32_t depth,
                            void *dst, uint32_t dst_slice, uint32_t dst_level,
                            uint32_t dst_x, uint32_t dst_y, uint32_t dst_z);
void navi3_cmd_copy_buffer_to_texture(void *cmdbuf, void *src, uint64_t src_offset,
                                      uint64_t bytes_per_row, uint64_t bytes_per_image,
                                      uint32_t width, uint32_t height, uint32_t depth,
                                      void *dst, uint32_t dst_slice, uint32_t dst_level,
                                      uint32_t dst_x, uint32_t dst_y, uint32_t dst_z);
void navi3_cmd_copy_texture_to_buffer(void *cmdbuf, void *src, uint32_t src_slice,
                                      uint32_t src_level, uint32_t src_x, uint32_t src_y,
                                      uint32_t src_z, uint32_t width, uint32_t height,
                                      uint32_t depth, void *dst, uint64_t dst_offset,
                                      uint64_t bytes_per_row, uint64_t bytes_per_image);
void navi3_cmd_generate_mipmaps(void *cmdbuf, void *texture);
void navi3_cmd_present(void *cmdbuf, void *texture);

/* Feature/capability status (unified contract for optional/unsupported features).
 * feature: 0=ray_tracing, 1=mesh_shaders, 2=tile_shaders, 3=iosurface_import,
 *          4=argument_buffers_tier2, 5=indirect_command_buffers
 * Returns 1 when supported by this backend build/runtime, else 0. */
uint32_t navi3_feature_supported(uint32_t feature);
/* Copies a stable status string (including unsupported reason). Returns required bytes incl. NUL. */
size_t navi3_feature_status(uint32_t feature, char *out, size_t cap);

/* ---- Ray tracing / mesh / tile (Vulkan-backed; feature-gated at runtime) ---- */

typedef struct Navi3RayTracingPipelineDesc {
    void* raygen_shader;
    void* miss_shader;
    void* closest_hit_shader;
    void* any_hit_shader;
    void* intersection_shader;
    void* callable_shader;
    uint32_t max_recursion_depth;
    uint32_t max_payload_size;
    uint32_t max_attribute_size;
} Navi3RayTracingPipelineDesc;

typedef struct Navi3MeshPipelineDesc {
    void* object_shader;
    void* mesh_shader;
    void* fragment_shader;
    uint32_t max_total_threads;
    uint32_t max_mesh_output_vertices;
    uint32_t max_mesh_output_primitives;
    uint32_t local_size_x;
    uint32_t local_size_y;
    uint32_t local_size_z;
} Navi3MeshPipelineDesc;

typedef struct Navi3TilePipelineDesc {
    void* tile_shader;
    uint32_t tile_width;
    uint32_t tile_height;
    uint32_t threadgroup_memory_length;
} Navi3TilePipelineDesc;

typedef struct Navi3AccelerationStructureBuildInfo {
    uint32_t kind; /* 0=BLAS triangles, 1=TLAS instances */
    uint32_t flags;
    uint32_t vertex_count;
    uint32_t vertex_format; /* 0 = R32G32B32_SFLOAT */
    uint64_t vertex_offset;
    uint64_t vertex_stride;
    void*    vertex_buffer;
    void*    index_buffer;
    uint64_t index_offset;
    uint32_t index_count;
    uint32_t index_type; /* 0=none,1=uint16,2=uint32 */
    void*    transform_buffer;
    uint64_t transform_offset;
    void*    instances_buffer;
    uint64_t instances_offset;
    uint32_t instance_count;
    uint32_t _pad0;
    void*    dst_as;
    void*    scratch_buffer;
    uint64_t scratch_offset;
    uint64_t scratch_size;
} Navi3AccelerationStructureBuildInfo;

void* navi3_rt_pipeline_create(void* vk_device, const Navi3RayTracingPipelineDesc* desc, char* errbuf, size_t errcap);
void  navi3_rt_pipeline_destroy(void* pipeline);
void* navi3_mesh_pipeline_create(void* vk_device, const Navi3MeshPipelineDesc* desc, char* errbuf, size_t errcap);
void  navi3_mesh_pipeline_destroy(void* pipeline);
void* navi3_tile_pipeline_create(void* vk_device, const Navi3TilePipelineDesc* desc, char* errbuf, size_t errcap);
void  navi3_tile_pipeline_destroy(void* pipeline);
void* navi3_acceleration_structure_create(void* vk_device, const Navi3AccelerationStructureBuildInfo* info, char* errbuf, size_t errcap);
void  navi3_acceleration_structure_destroy(void* as_handle);

void navi3_cmd_begin_ray_tracing(void* cmdbuf);
void navi3_cmd_set_rt_pipeline(void* cmdbuf, void* pipeline);
void navi3_cmd_build_acceleration_structure(void* cmdbuf, const Navi3AccelerationStructureBuildInfo* info);
void navi3_cmd_refit_acceleration_structure(void* cmdbuf, const Navi3AccelerationStructureBuildInfo* info);
void navi3_cmd_copy_acceleration_structure(void* cmdbuf, void* src, void* dst, uint32_t compact);
void navi3_cmd_write_acceleration_structure_size(void* cmdbuf, void* src, void* dst_buffer, uint64_t offset, uint32_t size_data_type);
void navi3_cmd_trace_rays(void* cmdbuf,
    void* raygen_sbt_buffer, uint64_t raygen_offset, uint64_t raygen_stride,
    void* miss_sbt_buffer, uint64_t miss_offset, uint64_t miss_stride, uint32_t miss_count,
    void* hit_sbt_buffer, uint64_t hit_offset, uint64_t hit_stride, uint32_t hit_count,
    void* callable_sbt_buffer, uint64_t callable_offset, uint64_t callable_stride, uint32_t callable_count,
    uint32_t width, uint32_t height, uint32_t depth);
void navi3_cmd_begin_mesh(void* cmdbuf);
void navi3_cmd_set_mesh_pipeline(void* cmdbuf, void* pipeline);
void navi3_cmd_draw_mesh_threadgroups(void* cmdbuf, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z);
void navi3_cmd_draw_mesh_threadgroups_indirect(void* cmdbuf, void* buffer, uint64_t offset, uint32_t draw_count, uint32_t stride);
void navi3_cmd_begin_tile(void* cmdbuf);
void navi3_cmd_set_tile_pipeline(void* cmdbuf, void* pipeline);
void navi3_cmd_dispatch_tile(void* cmdbuf, uint32_t groups_x, uint32_t groups_y, uint32_t groups_z);

#ifdef __cplusplus
}
#endif
#endif
