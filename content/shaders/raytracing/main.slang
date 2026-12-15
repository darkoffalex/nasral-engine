#include "_common.slang"
#include "_utils.slang"

struct MaterialSettings
{
    float4 color;
    float roughness;
    float metallic;
    float ao;
    float emission;
    float normal_mul;
};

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
    payload.normal = float3(0.0, 0.0, 0.0);
    payload.alpha = 0.0;
    payload.is_hit = 0;
    payload.bounce_count = 0;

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
    t_color[launch_index.xy] = float4(payload.color, payload.alpha);
    t_geometry[launch_index.xy] = float4(payload.hit_position, 1.0);
    t_normal[launch_index.xy] = payload.is_hit != 0
        ? float4(payload.normal * 0.5 + 0.5, 1.0)
        : float4(0.0);
}

// ============================================================================
// ШЕЙДЕР ПРОМАХА (ЛУЧ ПРОМАХНУЛСЯ)
// ============================================================================
[shader("miss")]
void missMain(inout RayPayload payload)
{
    payload.color = float3(1.0, 0.0, 0.0);
    payload.alpha = 0.0;
    payload.normal = float3(0.0, 0.0, 0.0);
    payload.is_hit = 0;
}

// ============================================================================
// ШЕЙДЕР БЛИЖАЙШЕГО ПОПАДАНИЯ
// ============================================================================
[shader("closesthit")]
void closestHitMain(inout RayPayload payload, BuiltInTriangleIntersectionAttributes attributes)
{
    // Положение точки пересечения
    payload.hit_position = WorldRayOrigin() + (RayTCurrent() * WorldRayDirection());

    // Индекс объекта (передается вместе с TLAS instance)
    const uint object_index = InstanceID();
    if (object_index >= MAX_OBJECTS){
        payload.color = float3(0.0, 0.0, 0.0);
        payload.alpha = 1.0;
        payload.normal = float3(0.0, 0.0, 0.0);
        payload.is_hit = 1;
        return;
    }

    // Интерполированные между вершинами атрибуты в точке пересечения
    HitVertexData hit_vertex;
    // Индекс материала
    uint material_index;
    // TBN матрица
    float3x3 tbn;

    // Загрузить интерполированные атрибуты вершин в точке пересечения
    if (!load_interpolated_hit_vertex(
        object_index,
        attributes,
        PrimitiveIndex(),
        hit_vertex,
        tbn,
        material_index))
    {
        payload.color = float3(1.0, 0.0, 0.0);
        payload.alpha = 1.0;
        payload.normal = float3(0.0, 0.0, 0.0);
        payload.is_hit = 1;
        return;
    }

    // Параметры материала
    const MaterialSettings material = s_materials.Load<MaterialSettings>(material_index * pc_push.mat_stride);

    // Данные из текстур
    const float4 tex_albedo = t_mat_albedo[material_index].SampleLevel(hit_vertex.uv, 0);
    const float3 tex_normal = t_mat_normal[material_index].SampleLevel(hit_vertex.uv, 0).rgb;
    const float tex_roughness = t_mat_roughness[material_index].SampleLevel(hit_vertex.uv, 0).r;
    const float tex_metallic = t_mat_metallic[material_index].SampleLevel(hit_vertex.uv, 0).r;
    const float3 tex_emission = t_mat_emission[material_index].SampleLevel(hit_vertex.uv, 0).rgb;

    // Итоговые параметры материала (с учетом текстур)
    const float alpha = material.color.a * tex_albedo.a * hit_vertex.color.a;
    float3 albedo = material.color.rgb * tex_albedo.rgb * hit_vertex.color.rgb;
    const float roughness = clamp(material.roughness * tex_roughness, 0.0, 1.0);
    const float metallic = clamp(material.metallic * tex_metallic, 0.0, 1.0);
    const float3 emission = material.emission * albedo * tex_emission;

    // Нормаль с учетом карты нормалей
    //float3 normal = hit_vertex.normal;
    float3 normal = normalize(tex_normal * 2.0 - 1.0);
    normal.xy *= material.normal_mul;
    normal = normalize(normal);
    normal = normalize(mul(tbn, normal));

    // Металлические поверхности получают albedo из одного отраженного луча.
    if (metallic > 0.5 && payload.bounce_count == 0)
    {
        float t_min = 0.001f;
        float t_max = 10000.0f;

        RayDesc reflected_ray;
        reflected_ray.Origin = payload.hit_position + (normalize(normal) * t_min);
        reflected_ray.Direction = normalize(reflect(WorldRayDirection(),normalize(normal)));
        reflected_ray.TMin = t_min;
        reflected_ray.TMax = t_max;

        RayPayload reflected_payload;
        reflected_payload.color = float3(0.0, 0.0, 0.0);
        reflected_payload.hit_position = float3(0.0, 0.0, 0.0);
        reflected_payload.normal = float3(0.0, 0.0, 0.0);
        reflected_payload.alpha = 0.0;
        reflected_payload.is_hit = 0;
        reflected_payload.bounce_count = payload.bounce_count + 1;

        TraceRay(u_tlas,
            RAY_FLAG_NONE,
            0xFF,
            0,
            0,
            0,
            reflected_ray,
            reflected_payload);

        albedo = reflected_payload.color;
    }

    payload.color = albedo;
    payload.normal = normal;
    payload.alpha = alpha;
    payload.is_hit = 1;
}