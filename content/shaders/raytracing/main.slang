#include "_common.slang"
#include "_utils.slang"

// ============================================================================
// ШЕЙДЕР ГЕНЕРАЦИИ (ЗАПУСКА) ЛУЧЕЙ
// ============================================================================
[shader("raygeneration")]
void rayGenMain()
{
    // Индекс луча
    const uint3 launch_index = DispatchRaysIndex();
    // Разрешение области запуска лучей (размер экрана)
    const uint3 launch_dimensions = DispatchRaysDimensions();
    // Получить точку области запуска (экран) в NDC пространстве
    const float2 uv = (float2(launch_index.xy) + 0.5) / float2(launch_dimensions.xy);
    const float2 ndc = float2(uv.x * 2.0 - 1.0, (1.0 - uv.y) * 2.0 - 1.0);

    // Получить точку в пространстве вида
    float4 view_position = mul(u_camera.proj_inverse, float4(ndc, 1.0, 1.0));
    view_position.xyz /= view_position.w;

    // Описать луч
    // - Положение в глобальном пространстве
    // - Направление в глобальном пространстве
    // - Минимальное и максимальное расстояние трассировки
    RayDesc ray;
    ray.Origin = u_camera.position.xyz;
    ray.Direction = normalize(mul(u_camera.view_inverse, float4(view_position.xyz, 0.0)).xyz);
    ray.TMin = u_camera.rt_t_min;
    ray.TMax = u_camera.rt_t_max;

    // Полезная нагрузка луча (результат пересечения)
    RayPayload payload;
    payload.color = float3(0.0, 0.0, 0.0);
    payload.hit_position = float3(0.0, 0.0, 0.0);

    // Трассировать луч
    TraceRay(u_tlas,
            RAY_FLAG_NONE,
            0xFF,
            0,
            0,
            0,
            ray,
            payload);

    // Запись результата
    t_color[launch_index.xy] = float4(payload.color, 1.0);
    t_geometry[launch_index.xy] = float4(payload.hit_position, 1.0);
    t_normal[launch_index.xy] = float4(0.0, 0.0, 0.0, 1.0);
}

// ============================================================================
// ШЕЙДЕР ПРОМАХА (ЛУЧ ПРОМАХНУЛСЯ)
// ============================================================================
[shader("miss")]
void missMain(inout RayPayload payload)
{
    payload.color = float3(0.0, 0.0, 0.0);
}

// ============================================================================
// ШЕЙДЕР БЛИЖАЙШЕГО ПОПАДАНИЯ
// ============================================================================
[shader("closesthit")]
void closestHitMain(inout RayPayload payload, BuiltInTriangleIntersectionAttributes attributes)
{
    // Положение точки пересечения
    payload.hit_position = WorldRayOrigin() + RayTCurrent() * WorldRayDirection();

    // Индекс объекта (передается вместе с TLAS instance)
    const uint object_index = InstanceID();
    if (object_index >= MAX_OBJECTS){
        payload.color = float3(0.0, 0.0, 0.0);
        return;
    }

    // Получить интерполированные данные в точке удара луча и индекс материала
    // В случае ошибки - вернуть красный цвет
    HitVertexData hit_vertex;
    uint material_index;
    if (!load_interpolated_hit_vertex(
        scene_geometries[object_index],
        attributes,
        PrimitiveIndex(),
        hit_vertex,
        material_index))
    {
        payload.color = float3(1.0, 0.0, 0.0);
        return;
    }

    //const float3 albedo = t_mat_albedo[material_index].SampleLevel(hit_vertex.uv, 0).rgb;
    const float3 normal = hit_vertex.normal * 0.5 + 0.5;
    payload.color = normal;
}