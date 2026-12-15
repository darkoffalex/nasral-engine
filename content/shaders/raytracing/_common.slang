#pragma once

// ============================================================================
// Константы, ограничивающие размеры массивов сцены
// ============================================================================
static const uint MAX_OBJECTS = 1024;
static const uint MAX_MATERIALS = 128;
static const uint MAX_LIGHTS = 64;
static const uint MAX_MESH_SURFACES = 5;

// ============================================================================
// Структуры данных, передаваемые между CPU и шейдерами трассировки
// ============================================================================

// Данные камеры (set = 0, binding = 0)
struct CameraData
{
    float4x4 view;
    float4x4 proj;
    float4x4 view_inverse;
    float4x4 proj_inverse;
    float4 position;
    float near_plane;
    float far_plane;
    float rt_t_min;
    float rt_t_max;
};

// Данные трансформаций объектов сцены
struct ObjectTransforms
{
    float4x4 model;
    float4x4 normals;
};

// Payload, передаваемый между ray generation, miss и closest-hit шейдерами
struct RayPayload
{
    float3 color;
    float3 hit_position;
    float3 normal;
    float alpha;
    uint is_hit;
    uint bounce_count;
};

// Диапазон индексов поверхности и индекс связанного материала
struct SurfaceRange
{
    uint index_offset;
    uint index_count;
    uint material_index;
    uint padding;
};

// Адреса буферов геометрии и диапазоны поверхностей объекта сцены
struct MeshGeometryInfo
{
    uint64_t vertex_buffer_address;
    uint64_t index_buffer_address;
    uint surfaces_count;
    uint padding;
    SurfaceRange surfaces[MAX_MESH_SURFACES];
};

// Скалярные поля сохраняют смещения и stride вершинного буфера C++ Vertex
struct MeshVertex
{
    float pos_x;
    float pos_y;
    float pos_z;

    float normal_x;
    float normal_y;
    float normal_z;

    float uv_x;
    float uv_y;

    float color_r;
    float color_g;
    float color_b;
    float color_a;
};

// Интерполированные атрибуты вершины в точке пересечения луча с треугольником
struct HitVertexData
{
    float3 normal;
    float2 uv;
    float4 color;
};

// Данные источника света (set = 4, binding = 0)
struct LightSource
{
    float4 position;
    float4 direction;
    float4 color;
    float4x4 space;
    float quadratic;
    float radius;
    float intensity;
    float cutoff_angle_in;
    float cutoff_angle_out;
    uint type;
};

// Индексы активных источников света (set = 4, binding = 1)
struct LightIndices
{
    uint count;
    uint active_indices[MAX_LIGHTS];
};

// ============================================================================
// Дескрипторы, буферы и Push Constants
// ============================================================================

// Push-константы
struct PushConstants
{
    uint mat_stride;
};
[[vk::push_constant]] PushConstants pc_push;

// Матрицы камеры
[[vk::binding(0, 0)]] ConstantBuffer<CameraData> u_camera;

// Матрицы трансформаций объектов (set = 1, binding = 0)
[[vk::binding(0, 1)]] StructuredBuffer<ObjectTransforms> s_objects;

// Параметры материалов (set = 2, binding = 0)
[[vk::binding(0, 2)]] ByteAddressBuffer s_materials;

// Текстуры параметров материалов (set = 3, bindings = 0..6)
[[vk::binding(0, 3)]] Sampler2D t_mat_albedo[MAX_MATERIALS];
[[vk::binding(1, 3)]] Sampler2D t_mat_normal[MAX_MATERIALS];
[[vk::binding(2, 3)]] Sampler2D t_mat_roughness[MAX_MATERIALS];
[[vk::binding(3, 3)]] Sampler2D t_mat_height[MAX_MATERIALS];
[[vk::binding(4, 3)]] Sampler2D t_mat_metallic[MAX_MATERIALS];
[[vk::binding(5, 3)]] Sampler2D t_mat_ao[MAX_MATERIALS];
[[vk::binding(6, 3)]] Sampler2D t_mat_emission[MAX_MATERIALS];

// Буферы источников света и активных индексов (set = 4)
[[vk::binding(0, 4)]] StructuredBuffer<LightSource> s_lights;
[[vk::binding(1, 4)]] StructuredBuffer<LightIndices> s_light_indices;

// TLAS и буферы геометрии сцены, а также выходные изображения (set = 5)
[[vk::binding(0, 5)]] RaytracingAccelerationStructure u_tlas;
[[vk::binding(1, 5)]] StructuredBuffer<MeshGeometryInfo> s_scene_geometries;
[[vk::binding(2, 5)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> t_color;
[[vk::binding(3, 5)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> t_geometry;
[[vk::binding(4, 5)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> t_normal;