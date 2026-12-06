struct CameraData
{
    float4x4 view;
    float4x4 proj;
    float4x4 view_inverse;
    float4x4 proj_inverse;
    float4 position;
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
[[vk::binding(0, 1)]] RaytracingAccelerationStructure u_tlas;
[[vk::binding(1, 1)]] StructuredBuffer<MeshGeometryInfo> scene_geometries;
[[vk::binding(2, 1)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> t_color;
[[vk::binding(3, 1)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> t_geometry;
[[vk::binding(4, 1)]] [[vk::image_format("rgba16f")]] RWTexture2D<float4> t_normal;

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
    ray.TMin = 0.001;
    ray.TMax = 100000.0;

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