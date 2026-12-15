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
 * Загружает вершины треугольника и интерполирует их атрибуты по барицентрическим координатам.
 *
 * @param geometry Данные геометрии объекта с адресами буферов вершин и индексов (см. _common.slang)
 * @param attributes Барицентрические координаты точки пересечения с треугольником.
 * @param primitive_index Индекс треугольника в BLAS.
 * @param hit_vertex Выходные интерполированные нормаль, UV-координаты и цвет вершины.
 * @param material_index Выходной индекс материала поверхности, содержащей треугольник.
 * @return true, если геометрия, примитив и материал допустимы и атрибуты успешно загружены.
 */
[ForceInline]
bool load_interpolated_hit_vertex(
    MeshGeometryInfo geometry,
    BuiltInTriangleIntersectionAttributes attributes,
    uint primitive_index,
    out HitVertexData hit_vertex,
    out uint material_index)
{
    // Значения по умолчанию (обнуление)
    hit_vertex.normal = float3(0.0, 0.0, 0.0);
    hit_vertex.uv = float2(0.0, 0.0);
    hit_vertex.color = float4(0.0, 0.0, 0.0, 0.0);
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

    hit_vertex.normal = float3(vertex0.normal_x, vertex0.normal_y, vertex0.normal_z) * barycentrics.x
        + float3(vertex1.normal_x, vertex1.normal_y, vertex1.normal_z) * barycentrics.y
        + float3(vertex2.normal_x, vertex2.normal_y, vertex2.normal_z) * barycentrics.z;

    hit_vertex.uv = float2(vertex0.uv_x, vertex0.uv_y) * barycentrics.x
        + float2(vertex1.uv_x, vertex1.uv_y) * barycentrics.y
        + float2(vertex2.uv_x, vertex2.uv_y) * barycentrics.z;

    hit_vertex.color = float4(vertex0.color_r, vertex0.color_g, vertex0.color_b, vertex0.color_a) * barycentrics.x
        + float4(vertex1.color_r, vertex1.color_g, vertex1.color_b, vertex1.color_a) * barycentrics.y
        + float4(vertex2.color_r, vertex2.color_g, vertex2.color_b, vertex2.color_a) * barycentrics.z;

    return true;
}