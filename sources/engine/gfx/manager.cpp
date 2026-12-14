#include "pch.h"
#include <nasral/gfx/manager.h>
#include <nasral/gfx/utils.h>
#include <nasral/gfx/entities/material.h>
#include <nasral/gfx/entities/screen_pass.h>
#include <nasral/gfx/entities/raytracing_pass.h>
#include <nasral/evt/utils.h>
#include <nasral/res/objects/project.h>
#include <nasral/inp/provider.h>
#include <nasral/ecs/view.h>
#include <nasral/engine.h>

namespace nasral::gfx
{
    Manager::Manager(Engine *e, const Config &config)
        : Subsystem(e, config)
        , renderer_(std::make_unique<Renderer>(e, config))
        , ecs_system_(std::make_unique<System>(this))
        , object_ubo_ids_(kMaxObjects)
        , material_ubo_ids_(kMaxMaterials)
        , screen_pass_ubo_ids_(kMaxScreenPasses)
        , light_ubo_ids_(kMaxLights)
    {
        log_info("Initializing manager...");
    }

    Manager::~Manager() {
        log_info("Manager destroyed");
    }

    void Manager::on_init()
    {
        // Зарезервировать память для идентификаторов источников света
        light_active_ids_.resize(kMaxLights);
        light_states_.resize(kMaxLights);

        // Слушать событие формирования списка ресурсов
        evl_res_reg_ = evt::Listener::reg(
            engine()->events(),
            evt::Type::eResourceRegistryChanged,
            evt::bind(this, &Manager::on_res_registry_changed));

        // Слушать событие изменения поверхности отображения
        evl_sfc_chg_ = evt::Listener::reg(
            engine()->events(),
            evt::Type::eDisplaySurfaceChanged,
            evt::bind(this, &Manager::on_display_surface_changed));
    }

    void Manager::on_update(const float delta) const
    {
        if (engine()->run()->state().has_no(run::StateFlags::eRunning))
            return;

        ecs_system_->update(delta);
    }

    void Manager::on_finalize() {
        // Сброс слушателей события
        evl_res_reg_.reset();
        evl_sfc_chg_.reset();

        // Очистка материалов и экранных проходов
        clear_materials();
        clear_screen_passes();
        clear_raytracing_passes();

        // Финализация ECS
        ecs_system_->finalize();
        log_info("Manager finalized");
    }

    void Manager::on_render() const
    {
        if (!renderer()->is_active())
            return;

        if (engine()->run()->state().has_no(run::StateFlags::eRunning))
            return;

        // Начало кадра
        renderer()->cmd_begin_frame();

        // Если нужно перестроить/обновить TLAS для трассировки лучей
        if (renderer()->is_tlas_dirty(true)){
            renderer()->cmd_build_tlas(engine()->gfx()->acquired_objects_count(), true);
        }

        // ECS-система рисует сцену
        ecs_system_->render();

        // Завершение кадра, показ результата
        renderer()->cmd_end_frame();
    }

    void Manager::update_cam_uniforms(const uniforms::Camera &uniforms, const uint32_t index) const {
        const auto& pd = renderer()->vk_device().physical_device();
        const auto& ubo = renderer()->vk_uniform_buffer(UniformBufferType::eView);
        assert(ubo.is_mapped());

        ubo.update_mapped(
            ubo_offset<uniforms::Camera>(pd, index),
            aligned_ubo<uniforms::Camera>(pd),
            &uniforms);
    }

    void Manager::update_obj_uniforms(const uniforms::Object &uniforms, const uint32_t index) const {
        const auto& pd = renderer()->vk_device().physical_device();
        const auto& ubo = renderer()->vk_uniform_buffer(UniformBufferType::eObjects);
        assert(ubo.is_mapped());

        ubo.update_mapped(
            sbo_offset<uniforms::Object>(pd, index),
            aligned_sbo<uniforms::Object>(pd),
            &uniforms);
    }

    void Manager::update_rt_geometry_info(const uniforms::MeshGeometryInfo& geometry_info, const uint32_t index) const {
        const auto& pd = renderer()->vk_device().physical_device();
        const auto& ubo = renderer()->vk_uniform_buffer(UniformBufferType::eRTSceneData);
        assert(ubo.is_mapped());

        ubo.update_mapped(
            sbo_offset<uniforms::MeshGeometryInfo>(pd, index),
            aligned_sbo<uniforms::MeshGeometryInfo>(pd),
            &geometry_info);
    }

    void Manager::update_mat_uniforms(const uniforms::Material &uniforms, const uint32_t index) const {
        const auto& pd = renderer()->vk_device().physical_device();
        const auto& ubo = renderer()->vk_uniform_buffer(UniformBufferType::eMaterials);
        assert(ubo.is_mapped());

        ubo.update_mapped(
            sbo_offset<biggest_of_t<uniforms::Material>>(pd, index),
            aligned_sbo<biggest_of_t<uniforms::Material>>(pd),
            &uniforms);
    }

    void Manager::update_mat_textures(const TextureBindingInfo &info, const uint32_t index) const {
        const auto& ld = renderer()->vk_device().logical_device();
        const auto& raster_ds = renderer()->vk_rasterization_d_set(UniformRasterDSetType::eMaterialTextures);
        const auto& raytracing_ds = renderer()->vk_raytracing_d_set(UniformRaytracingDSetType::eMaterialTextures);
        const auto& ts = renderer()->vk_texture_sampler(info.sampler_type);

        assert(index < kMaxMaterials);
        assert(raster_ds);
        assert(raytracing_ds);

        vk::DescriptorImageInfo image_info{};
        image_info.setSampler(ts)
                  .setImageView(info.texture.image_view)
                  .setImageLayout(vk::ImageLayout::eShaderReadOnlyOptimal);

        const auto binding = static_cast<uint32_t>(info.type);
        std::array writes{
            vk::WriteDescriptorSet()
                .setDstSet(raster_ds)
                .setDstBinding(binding)
                .setDstArrayElement(index)
                .setDescriptorType(vk::DescriptorType::eCombinedImageSampler)
                .setDescriptorCount(1)
                .setImageInfo(image_info),
            vk::WriteDescriptorSet()
                .setDstSet(raytracing_ds)
                .setDstBinding(binding)
                .setDstArrayElement(index)
                .setDescriptorType(vk::DescriptorType::eCombinedImageSampler)
                .setDescriptorCount(1)
                .setImageInfo(image_info)
        };

        ld.updateDescriptorSets(writes, {});
    }

    void Manager::update_screen_pass_uniforms(const uniforms::ScreenPass &uniforms, const uint32_t index) const {
        const auto& pd = renderer()->vk_device().physical_device();
        const auto& ubo = renderer()->vk_uniform_buffer(UniformBufferType::eScreenPasses);
        assert(ubo.is_mapped());

        ubo.update_mapped(
            sbo_offset<biggest_of_t<uniforms::ScreenPass>>(pd, index),
            aligned_sbo<biggest_of_t<uniforms::ScreenPass>>(pd),
            &uniforms);
    }

    void Manager::update_light_uniforms(const uniforms::LightSettings &uniforms, const uint32_t index) const {
        const auto& pd = renderer()->vk_device().physical_device();
        const auto& ubo = renderer()->vk_uniform_buffer(UniformBufferType::eLightSources);
        assert(ubo.is_mapped());

        ubo.update_mapped(
            sbo_offset<uniforms::LightSettings>(pd, index),
            aligned_sbo<uniforms::LightSettings>(pd),
            &uniforms);
    }

    void Manager::update_light_states_unsafe(const std::vector<uint32_t> &ids, const bool active) {
        const auto& ubo = renderer()->vk_uniform_buffer(UniformBufferType::eLightSourcesActive);
        assert(ubo.is_mapped());

        // Обновить таблице состояний источников
        const uint8_t state_val = active ? 1 : 0;
        for (const auto& id : ids){
            if (id < light_states_.size()){
                light_states_[id] = state_val;
            }
        }

        // Пересобрать список активных индексов
        light_active_ids_.clear();
        for (uint32_t i = 0; i < static_cast<uint32_t>(light_states_.size()); ++i){
            if (light_states_[i]){
                light_active_ids_.push_back(i);
            }
        }

        // Обновить GPU storage buffer
        auto* pids = static_cast<uniforms::LightIndices*>(ubo.mapped_ptr());
        pids->count = static_cast<uint32_t>(light_active_ids_.size());
        std::fill_n(pids->indices, kMaxLights, 0);
        std::memcpy(pids->indices, light_active_ids_.data(), light_active_ids_.size() * sizeof(uint32_t));
    }

    void Manager::update_light_states(const std::vector<uint32_t> &ids, const bool active) {
        std::lock_guard lock(light_ids_mutex_);
        update_light_states_unsafe(ids, active);
    }

    void Manager::update_tlas_instance(const TlasInstanceDesc& desc, const uint32_t index) const
    {
        // Для каждого кадра создан свой TLAS буфер
        for (size_t frame = 0; frame < config().max_frames_in_flight; ++frame)
        {
            // Получить указатель на буфер TLAS
            const auto& buffer = renderer()->vk_tlas_instance_buffer(frame);
            auto* instances = static_cast<vk::AccelerationStructureInstanceKHR*>(buffer.mapped_ptr());

            // Обновить соответствующий instance в буфере TLAS
            auto& instance = instances[index];

            // Установить основное
            instance.setInstanceCustomIndex(desc.index);
            instance.setInstanceShaderBindingTableRecordOffset(0);
            instance.setFlags(vk::GeometryInstanceFlagBitsKHR::eTriangleFacingCullDisable);

            // Установить опциональное
            if (desc.transform.has_value()) instance.setTransform(to_vk_transform(desc.transform.value()));
            if (desc.blas_address.has_value()) instance.setAccelerationStructureReference(desc.blas_address.value());
            if (desc.mask.has_value()) instance.setMask(desc.mask.value());
        }

        // Требуется перестроение/обновление TLAS
        renderer()->mark_tlas_dirty();
    }

    uint32_t Manager::acquire_object_id()
    {
        renderer()->mark_tlas_dirty();
        return object_ubo_ids_.acquire();
    }

    uint32_t Manager::acquire_material_id()
    {
        return material_ubo_ids_.acquire();
    }

    uint32_t Manager::acquire_screen_pass_id()
    {
        return screen_pass_ubo_ids_.acquire();
    }

    uint32_t Manager::acquire_light_id()
    {
        return light_ubo_ids_.acquire();
    }

    size_t Manager::acquired_objects_count() const
    {
        return object_ubo_ids_.acquired_count();
    }

    size_t Manager::acquired_materials_count() const
    {
        return material_ubo_ids_.acquired_count();
    }

    size_t Manager::acquired_screen_passes_count() const
    {
        return screen_pass_ubo_ids_.acquired_count();
    }

    size_t Manager::acquired_lights_count() const
    {
        return light_ubo_ids_.acquired_count();
    }

    void Manager::release_object_id(const uint32_t id)
    {
        object_ubo_ids_.release(id);
        renderer()->mark_tlas_dirty();
    }

    void Manager::release_material_id(const uint32_t id)
    {
        material_ubo_ids_.release(id);
    }

    void Manager::release_screen_pass_id(const uint32_t id)
    {
        screen_pass_ubo_ids_.release(id);
    }

    void Manager::release_light_id(const uint32_t id)
    {
        light_ubo_ids_.release(id);
    }

    ecs::EntityId Manager::add_material(const MaterialDesc &desc) {
        auto* ecs = engine()->ecs();
        const auto entity = ecs->spawn();
        MaterialView::setup(ecs, entity, desc);
        materials_.emplace_back(entity);
        return entity;
    }

    ecs::EntityId Manager::find_material(const UniqueId &id) const {
        for (auto e : materials_) {
            if (auto node = engine()->ecs()->as_view<MaterialView>(e); node.has_value()) {
                if (node->uid() == id) {
                    return node->id();
                }
            }
        }
        return ecs::EntityId::invalid();
    }

    void Manager::remove_material(const ecs::EntityId &id) {
        materials_.erase(std::remove_if(materials_.begin(), materials_.end(), [&](const auto& n){
            return n == id;
        }), materials_.end());

        engine()->ecs()->add_components<ecs::DestroyComponent>(id, {});
    }

    void Manager::remove_material(const UniqueId &id) {
        const auto to_erase = std::remove_if(materials_.begin(), materials_.end(), [&](const auto& n){
            auto node = engine()->ecs()->as_view<MaterialView>(n);
            return node.has_value() && node->uid() == id;
        });
        materials_.erase(to_erase, materials_.end());
        engine()->ecs()->add_components<ecs::DestroyComponent>(*to_erase, {});
    }

    void Manager::clear_materials() {
        for (auto e : materials_) {
            if (auto node = engine()->ecs()->as_view<MaterialView>(e); node.has_value()) {
                node->destroy(true);
            }
        }
        materials_.clear();
    }

    ecs::EntityId Manager::add_screen_pass(const ScreenPassDesc &desc) {
        auto* ecs = engine()->ecs();
        const auto entity = ecs->spawn();
        ScreenPassView::setup(ecs, entity, desc);
        screen_passes_.emplace_back(entity);
        return entity;
    }

    ecs::EntityId Manager::find_screen_pass(const UniqueId &id) const {
        for (auto e : screen_passes_) {
            if (auto node = engine()->ecs()->as_view<ScreenPassView>(e); node.has_value()) {
                if (node->uid() == id) {
                    return node->id();
                }
            }
        }
        return ecs::EntityId::invalid();
    }

    ecs::EntityId Manager::find_first_screen_pass() const
    {
        // Алиасы компонентов
        using ScreenPass  = ScreenPassComponent;
        using Next        = ecs::NextComponent;
        using Prev        = ecs::PrevComponent;
        using Dirty       = ecs::DirtyStateComponent;

        // Для ситуации кода походов больше одного - первый тот, у которого есть следующий но нет предыдущего
        {
            const auto screen_pass = engine()->ecs()->view<
                ScreenPass,
                Next>(ecs::kMaskOf<Prev, Dirty>).begin();

            if (screen_pass) {
                auto&& [e, sp, next] = *screen_pass;
                return e;
            }
        }


        // Если проход один - у него нет ни предыдущего ни следующего
        const auto screen_pass = engine()->ecs()->view<
            ScreenPass>(ecs::kMaskOf<Next, Prev, Dirty>).begin();

        if (!screen_pass) return ecs::EntityId::invalid();
        auto&& [e, sp] = *screen_pass;
        return e;
    }

    void Manager::remove_screen_pass(const ecs::EntityId &id) {
        screen_passes_.erase(std::remove_if(screen_passes_.begin(), screen_passes_.end(), [&](const auto& n){
            return n == id;
        }), screen_passes_.end());

        engine()->ecs()->add_components<ecs::DestroyComponent>(id, {});
    }

    void Manager::remove_screen_pass(const UniqueId &id) {
        const auto to_erase = std::remove_if(screen_passes_.begin(), screen_passes_.end(), [&](const auto& n){
            auto node = engine()->ecs()->as_view<ScreenPassView>(n);
            return node.has_value() && node->uid() == id;
        });
        screen_passes_.erase(to_erase, screen_passes_.end());
        engine()->ecs()->add_components<ecs::DestroyComponent>(*to_erase, {});
    }

    void Manager::clear_screen_passes() {
        for (auto e : screen_passes_) {
            if (auto node = engine()->ecs()->as_view<ScreenPassView>(e); node.has_value()) {
                node->destroy(true);
            }
        }
        screen_passes_.clear();
    }

    ecs::EntityId Manager::add_raytracing_pass(const RayTracingPassDesc &desc) {
        auto* ecs = engine()->ecs();
        const auto entity = ecs->spawn();
        RayTracingPassView::setup(ecs, entity, desc);
        raytracing_passes_.emplace_back(entity);
        return entity;
    }

    ecs::EntityId Manager::find_raytracing_pass(const UniqueId &id) const {
        for (auto e : raytracing_passes_) {
            if (auto node = engine()->ecs()->as_view<RayTracingPassView>(e); node.has_value()) {
                if (node->uid() == id) {
                    return node->id();
                }
            }
        }
        return ecs::EntityId::invalid();
    }

    ecs::EntityId Manager::find_first_raytracing_pass() const
    {
        // Алиасы компонентов
        using RayTracingPass = RayTracingPassComponent;
        using Next           = ecs::NextComponent;
        using Prev           = ecs::PrevComponent;
        using Dirty          = ecs::DirtyStateComponent;

        // Для ситуации когда проходов больше одного - первый тот, у которого есть следующий но нет предыдущего
        {
            const auto rt_pass = engine()->ecs()->view<
                RayTracingPass,
                Next>(ecs::kMaskOf<Prev, Dirty>).begin();

            if (rt_pass) {
                auto&& [e, rtp, next] = *rt_pass;
                return e;
            }
        }

        // Если проход один - у него нет ни предыдущего ни следующего
        const auto rt_pass = engine()->ecs()->view<
            RayTracingPass>(ecs::kMaskOf<Next, Prev, Dirty>).begin();

        if (!rt_pass) return ecs::EntityId::invalid();
        auto&& [e, rtp] = *rt_pass;
        return e;
    }

    void Manager::remove_raytracing_pass(const ecs::EntityId &id) {
        raytracing_passes_.erase(std::remove_if(raytracing_passes_.begin(), raytracing_passes_.end(), [&](const auto& n){
            return n == id;
        }), raytracing_passes_.end());

        engine()->ecs()->add_components<ecs::DestroyComponent>(id, {});
    }

    void Manager::remove_raytracing_pass(const UniqueId &id) {
        const auto to_erase = std::remove_if(raytracing_passes_.begin(), raytracing_passes_.end(), [&](const auto& n){
            auto node = engine()->ecs()->as_view<RayTracingPassView>(n);
            return node.has_value() && node->uid() == id;
        });
        raytracing_passes_.erase(to_erase, raytracing_passes_.end());
        engine()->ecs()->add_components<ecs::DestroyComponent>(*to_erase, {});
    }

    void Manager::clear_raytracing_passes() {
        for (auto e : raytracing_passes_) {
            if (auto node = engine()->ecs()->as_view<RayTracingPassView>(e); node.has_value()) {
                node->destroy(true);
            }
        }
        raytracing_passes_.clear();
    }

    void Manager::on_res_registry_changed(const evt::Arg &arg)
    {
        const auto reason = evt::from_arg<evt::ChangeReason>(arg);

        if (reason == evt::ChangeReason::eInitial)
        {
            const auto res_id = engine()->res()->find_project().value_or(res::kInvalidResourceId);
            auto* res = engine()->res()->get(res_id);
            const auto* proj = dynamic_cast<res::ProjectFile*>(res);

            assert(res && "Wrong project file resource");
            assert(res->status() == res::Status::eLoaded && "Project file resource is not loaded");
            assert(proj && "Project file resource is not a project file");

            // Сформировать список материалов растеризации
            for (const auto& mat_desc : proj->materials()){
                add_material(mat_desc);
            }

            // Сформировать список эффектов экрана
            for (const auto& sp_desc : proj->screen_passes()){
                add_screen_pass(sp_desc);
            }

            // Сформировать список проходов трассировки лучей
            for (const auto& rt_desc : proj->rt_passes()){
                add_raytracing_pass(rt_desc);
            }

            // Список материалов готов
            engine()->events()->send_deferred(
                evt::Type::eMaterialRegistryChanged,
                evt::ChangeReason::eInitial);
        }
    }

    void Manager::on_display_surface_changed([[maybe_unused]] const evt::Arg &arg) const
    {
        renderer()->mark_surface_dirty();
    }
}
