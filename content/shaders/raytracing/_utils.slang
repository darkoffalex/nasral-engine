#pragma once
#include "_common.slang"

// ============================================================================
// УТИЛИТЫ РАБОТЫ С ПЕРЕСЕЧЕНИЯМИ ГЕОМЕТРИИ
// ============================================================================

/**
 * Находит материал поверхности, которой принадлежит примитив BLAS.
 *
 * @param geometry Данные геометрии объекта, включая диапазоны индексов поверхностей.
 * @param primitive_index Индекс треугольника в BLAS.
 * @param material_index Выходной индекс материала найденной поверхности.
 * @return true, если для примитива найдена поверхность с допустимым индексом материала.
 */
[ForceInline]
bool find_primitive_material(MeshGeometryInfo geometry, uint primitive_index, out uint material_index)
{
    // Индекс материала (по умолчанию 0)
    material_index = 0;

    // Получить первый индекс индекса для данного примитива (треугольника)
    const uint first_index = primitive_index * 3;

    // Проверка на превышение кол-ва материалов
    if (geometry.surfaces_count > MAX_MESH_SURFACES)
    {
        return false;
    }

    // Пройтись по всем поверхностям и проверить принадлежность треугольника этим поверхностям
    for (uint surface_index = 0; surface_index < geometry.surfaces_count; ++surface_index)
    {
        const SurfaceRange surface = geometry.surfaces[surface_index];
        if (surface.index_count < 3 || first_index < surface.index_offset){
            continue;
        }

        const uint surface_index_offset = first_index - surface.index_offset;
        if (surface_index_offset <= surface.index_count - 3){
            material_index = surface.material_index;
            return material_index < MAX_MATERIALS;
        }
    }

    return false;
}

/**
 * Строит матрицу касательного пространства треугольника в мировом пространстве.
 *
 * @param vertex0 Первая вершина треугольника.
 * @param vertex1 Вторая вершина треугольника.
 * @param vertex2 Третья вершина треугольника.
 * @param object_index Индекс объекта для получения матриц модели и нормалей.
 * @return Матрица преобразования из касательного пространства в мировое.
 */
[ForceInline]
float3x3 build_tbn(
    MeshVertex vertex0,
    MeshVertex vertex1,
    MeshVertex vertex2,
    uint object_index)
{
    // Матрица модели объекта
    const float4x4 model = s_objects[object_index].model;

    // Ребра треугольника
    const float3 position0 = mul(model, float4(vertex0.pos_x, vertex0.pos_y, vertex0.pos_z, 1.0)).xyz;
    const float3 position1 = mul(model, float4(vertex1.pos_x, vertex1.pos_y, vertex1.pos_z, 1.0)).xyz;
    const float3 position2 = mul(model, float4(vertex2.pos_x, vertex2.pos_y, vertex2.pos_z, 1.0)).xyz;
    const float3 edge1 = position1 - position0;
    const float3 edge2 = position2 - position0;

    // Изменения UV координат на ребрах
    const float2 uv0 = float2(vertex0.uv_x, vertex0.uv_y);
    const float2 uv1 = float2(vertex1.uv_x, vertex1.uv_y);
    const float2 uv2 = float2(vertex2.uv_x, vertex2.uv_y);
    float2 deltaUV1 = uv1 - uv0;
    float2 deltaUV2 = uv2 - uv0;

    // Обратный определитель
    float f = 1.0 / (deltaUV1.x * deltaUV2.y - deltaUV2.x * deltaUV1.y);

    // Тангент (касательный вектор)
    float3 tangent = normalize(float3(
        f * (deltaUV2.y * edge1.x - deltaUV1.y * edge2.x),
        f * (deltaUV2.y * edge1.y - deltaUV1.y * edge2.y),
        f * (deltaUV2.y * edge1.z - deltaUV1.y * edge2.z)
    ));

    // Битангент (второй касательный вектор)
    float3 bitangent = normalize(float3(
        f * (-deltaUV2.x * edge1.x + deltaUV1.x * edge2.x),
        f * (-deltaUV2.x * edge1.y + deltaUV1.x * edge2.y),
        f * (-deltaUV2.x * edge1.z + deltaUV1.x * edge2.z)
    ));

    // Общая нормаль треугольника (используем матрицу нормалей для корректности)
    const float3 local_normal = float3(
        vertex0.normal_x + vertex1.normal_x + vertex2.normal_x,
        vertex0.normal_y + vertex1.normal_y + vertex2.normal_y,
        vertex0.normal_z + vertex1.normal_z + vertex2.normal_z);
    const float3 normal = normalize(mul((float3x3)s_objects[object_index].normals, local_normal));

    // Ортогонализация Грама-Шмидта для TBN
    float3 T = normalize(tangent);
    float3 N = normalize(normal);
    T = normalize(T - dot(T, N) * N);
    float3 B = normalize(cross(N, T));
    return transpose(float3x3(T, B, N));
}

/**
 * Загружает вершины треугольника и интерполирует их атрибуты по барицентрическим координатам.
 *
 * @param object_index Индекс объекта, используемый для чтения матриц model и normals.
 * @param attributes Барицентрические координаты точки пересечения с треугольником.
 * @param primitive_index Индекс треугольника в BLAS.
 * @param hit_vertex Выходные интерполированные нормаль, UV-координаты и цвет вершины.
 * @param tbn Выходная матрица касательного пространства в мировом пространстве.
 * @param material_index Выходной индекс материала поверхности, содержащей треугольник.
 * @return true, если геометрия, примитив и материал допустимы и атрибуты успешно загружены.
 */
[ForceInline]
bool load_interpolated_hit_vertex(
    uint object_index,
    BuiltInTriangleIntersectionAttributes attributes,
    uint primitive_index,
    out HitVertexData hit_vertex,
    out float3x3 tbn,
    out uint material_index)
{
    // Получить данные о геометрии объекта
    MeshGeometryInfo geometry = s_scene_geometries[object_index];

    // Значения по умолчанию (обнуление)
    hit_vertex.normal = float3(0.0, 0.0, 0.0);
    hit_vertex.uv = float2(0.0, 0.0);
    hit_vertex.color = float4(0.0, 0.0, 0.0, 0.0);
    tbn = float3x3(
        1.0, 0.0, 0.0,
        0.0, 1.0, 0.0,
        0.0, 0.0, 1.0);
    material_index = 0;

    // Если не заданы геометрические буферы и не удается найти соответствующий материал
    if (geometry.vertex_buffer_address == 0 ||
        geometry.index_buffer_address == 0 ||
        !find_primitive_material(geometry, primitive_index, material_index))
    {
        return false;
    }

    // Получить индекс первого индекса вершины треугольника
    const uint first_index = primitive_index * 3;

    // Указатель на память буфера индексов и вершин
    uint* indices = (uint*)geometry.index_buffer_address;
    MeshVertex* vertices = (MeshVertex*)geometry.vertex_buffer_address;

    // Получить данные вершин треугольника
    const MeshVertex vertex0 = vertices[indices[first_index]];
    const MeshVertex vertex1 = vertices[indices[first_index + 1]];
    const MeshVertex vertex2 = vertices[indices[first_index + 2]];

    // Используя барицентрические координаты точки пересечения интерполировать значения
    const float3 barycentrics = float3(
        1.0 - attributes.barycentrics.x - attributes.barycentrics.y,
        attributes.barycentrics.x,
        attributes.barycentrics.y);

    // Нормаль
    hit_vertex.normal = float3(vertex0.normal_x, vertex0.normal_y, vertex0.normal_z) * barycentrics.x
        + float3(vertex1.normal_x, vertex1.normal_y, vertex1.normal_z) * barycentrics.y
        + float3(vertex2.normal_x, vertex2.normal_y, vertex2.normal_z) * barycentrics.z;

    hit_vertex.normal = mul((float3x3)s_objects[object_index].normals, hit_vertex.normal);
    hit_vertex.normal = normalize(hit_vertex.normal);

    // UV
    hit_vertex.uv = float2(vertex0.uv_x, vertex0.uv_y) * barycentrics.x
        + float2(vertex1.uv_x, vertex1.uv_y) * barycentrics.y
        + float2(vertex2.uv_x, vertex2.uv_y) * barycentrics.z;

    // Цвет
    hit_vertex.color = float4(vertex0.color_r, vertex0.color_g, vertex0.color_b, vertex0.color_a) * barycentrics.x
        + float4(vertex1.color_r, vertex1.color_g, vertex1.color_b, vertex1.color_a) * barycentrics.y
        + float4(vertex2.color_r, vertex2.color_g, vertex2.color_b, vertex2.color_a) * barycentrics.z;

    tbn = build_tbn(vertex0, vertex1, vertex2, object_index);

    return true;
}