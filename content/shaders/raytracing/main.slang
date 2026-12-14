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

struct RayPayload
{
    float3 color;
    float3 hit_position;
};

struct SurfaceRange
{
    uint index_offset;
    uint index_count;
    uint material_index;
    uint padding;
};

struct MeshGeometryInfo
{
    uint64_t vertex_buffer_address;
    uint64_t index_buffer_address;
    uint surfaces_count;
    uint padding;
    SurfaceRange surfaces[5];
};

[[vk::binding(0, 0)]] ConstantBuffer<CameraData> u_camera;
[[vk::binding(0, 1)]] ByteAddressBuffer s_materials;

static const uint MAX_MATERIALS = 128;
static const uint MAX_LIGHTS = 64;
[[vk::binding(0, 2)]] Sampler2D t_mat_albedo[MAX_MATERIALS];
[[vk::binding(1, 2)]] Sampler2D t_mat_normal[MAX_MATERIALS];
[[vk::binding(2, 2)]] Sampler2D t_mat_roughness[MAX_MATERIALS];
[[vk::binding(3, 2)]] Sampler2D t_mat_height[MAX_MATERIALS];
[[vk::binding(4, 2)]] Sampler2D t_mat_metallic[MAX_MATERIALS];
[[vk::binding(5, 2)]] Sampler2D t_mat_ao[MAX_MATERIALS];
[[vk::binding(6, 2)]] Sampler2D t_mat_emission[MAX_MATERIALS];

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
[[vk::binding(0, 3)]] StructuredBuffer<LightSource> s_lights;

struct LightIndices
{
    uint count;
    uint active_indices[MAX_LIGHTS];
};
[[vk::binding(1, 3)]] StructuredBuffer<LightIndices> s_light_indices;

[[vk::binding(0, 4)]] RaytracingAccelerationStructure u_tlas;
[[vk::binding(1, 4)]] StructuredBuffer<MeshGeometryInfo> scene_geometries;
[[vk::binding(2, 4)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> t_color;
[[vk::binding(3, 4)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> t_geometry;
[[vk::binding(4, 4)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> t_normal;

[shader("raygeneration")]
void rayGenMain()
{
    const uint3 launch_index = DispatchRaysIndex();
    const uint3 launch_dimensions = DispatchRaysDimensions();
    const float2 uv = (float2(launch_index.xy) + 0.5) / float2(launch_dimensions.xy);
    const float2 ndc = float2(uv.x * 2.0 - 1.0, (1.0 - uv.y) * 2.0 - 1.0);

    float4 view_position = mul(u_camera.proj_inverse, float4(ndc, 1.0, 1.0));
    view_position.xyz /= view_position.w;

    RayDesc ray;
    ray.Origin = u_camera.position.xyz;
    ray.Direction = normalize(mul(u_camera.view_inverse, float4(view_position.xyz, 0.0)).xyz);
    float cos_theta = max(-normalize(view_position.xyz).z, 0.0001);
    ray.TMin = u_camera.rt_t_min;
    ray.TMax = u_camera.rt_t_max;

    RayPayload payload;
    payload.color = float3(0.0, 0.0, 0.0);
    payload.hit_position = float3(0.0, 0.0, 0.0);
    TraceRay(u_tlas, RAY_FLAG_NONE, 0xFF, 0, 0, 0, ray, payload);

    t_color[launch_index.xy] = float4(payload.color, 1.0);
    t_geometry[launch_index.xy] = float4(payload.hit_position, 1.0);
    t_normal[launch_index.xy] = float4(0.0, 0.0, 0.0, 1.0);
}

[shader("miss")]
void missMain(inout RayPayload payload)
{
    payload.color = float3(0.0, 0.0, 0.0);
}

[shader("closesthit")]
void closestHitMain(inout RayPayload payload, BuiltInTriangleIntersectionAttributes attributes)
{
    payload.color = float3(1.0, 0.0, 0.0);
    payload.hit_position = WorldRayOrigin() + RayTCurrent() * WorldRayDirection();
}