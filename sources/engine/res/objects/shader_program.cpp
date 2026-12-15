#include "pch.h"
#include <nasral/res/objects/shader_program.h>
#include <nasral/res/manager.h>
#include <nasral/engine.h>
#include <nasral/gfx/utils.h>

namespace nasral::res
{
    ShaderProgram::ShaderProgram(Manager* manager, const ResourceId& id, Loader<Data>::Ptr loader)
        : Resource(manager, id, Type::eShaderProgram)
        , loader_(std::move(loader))
        , program_type_(gfx::ShaderProgramType::eRasterization)
    {}

    ShaderProgram::~ShaderProgram()
    {
        sbt_buffer_.reset();
        vk_pipeline_.reset();
        RES_LOG_DESTRUCTION();
    }

    void ShaderProgram::load() noexcept
    {
        assert(loader_ != nullptr && "Loader is null");
        if (status() == Status::eLoaded){
            return;
        }

        const auto full_path = subsystem()->path(id(), true);

        try
        {
            const auto data = loader_->load(full_path);
            if (!data.has_value()){
                throw std::runtime_error("Failed to load shader program file: " + full_path);
            }

            // Код шейдера
            const auto& shader_code = data.value().code;
            // Тип программы (rasterization, screen space, raytracing, compute, etc.)
            program_type_ = data.value().program_type;

            // Получить renderer и устройство
            const auto* renderer = subsystem()->engine()->gfx()->renderer();
            auto& vd = renderer->vk_device();

            // Создать шейдерный модуль
            auto vk_shader_module = vd.logical_device().createShaderModuleUnique(
                vk::ShaderModuleCreateInfo()
                .setCodeSize(shader_code.size() * sizeof(uint32_t))
                .setPCode(shader_code.data())
            );

            // Инициализация в зависимости от типа программы
            switch (program_type())
            {
            case gfx::ShaderProgramType::eRasterization:
            case gfx::ShaderProgramType::eScreenPass:
                init_rasterization_pipeline(vk_shader_module.get(), data.value().entry_points);
                break;
            case gfx::ShaderProgramType::eRaytracing:
                init_raytracing_pipeline(vk_shader_module.get(), data.value().entry_points);
                break;
            case gfx::ShaderProgramType::eCompute:
                init_compute_pipeline(vk_shader_module.get(), data.value().entry_points);
                break;
            default:
                throw std::runtime_error("Invalid shader program type");
            }

        }
        catch (const std::exception& e){
            set_status(Status::eError);
            set_error(error() == Error::eNone ? loader_->error() : error());
            RES_LOG_ERROR(error(), e.what());
            return;
        }

        set_status(Status::eLoaded);
        set_error(Error::eNone);
        RES_LOG_LOADED();
    }

    gfx::handles::ShaderProgram ShaderProgram::render_handles() const {
        gfx::handles::ShaderProgram handles;
        handles.pipeline = vk_pipeline();
        handles.rt.raygen_region = sbt_raygen_region_;
        handles.rt.miss_region = sbt_miss_region_;
        handles.rt.hit_region = sbt_hit_region_;
        handles.rt.callable_region = sbt_callable_region_;
        return handles;
    }

    void ShaderProgram::init_rasterization_pipeline(
        const vk::ShaderModule& module,
        const std::vector<Data::EntryPointInfo>& entry_points)
    {
        // Данный метод может только инициализировать конвейер растеризации и пост-обработки
        assert((program_type() == gfx::ShaderProgramType::eRasterization
            || program_type() == gfx::ShaderProgramType::eScreenPass) && "Invalid shader program type");

        // Получить рендерер
        const auto* renderer = subsystem()->engine()->gfx()->renderer();
        auto& vd = renderer->vk_device();

        /** 1. Входные данные **/

        // Vulkan позволяет привязывать сразу несколько вершинных буферов.
        // Это может быть полезно в том случае, если буферы хранят разную информацию.
        std::array<vk::VertexInputBindingDescription, 1> vertex_input_bindings = {
            vk::VertexInputBindingDescription()
            .setBinding(0)
            .setStride(sizeof(gfx::Vertex))
            .setInputRate(vk::VertexInputRate::eVertex)
        };

        // Описываем атрибуты вершин
        // Для каждого атрибута можно указать, к какому буферу он относится (binding)
        std::array<vk::VertexInputAttributeDescription, 4> vertex_input_attributes = {
            // Положение
            vk::VertexInputAttributeDescription()
            .setLocation(0)
            .setBinding(0)
            .setFormat(vk::Format::eR32G32B32Sfloat)
            .setOffset(offsetof(gfx::Vertex, pos)),

            // Нормаль
            vk::VertexInputAttributeDescription()
            .setLocation(1)
            .setBinding(0)
            .setFormat(vk::Format::eR32G32B32Sfloat)
            .setOffset(offsetof(gfx::Vertex, normal)),

            // Текстурные координаты
            vk::VertexInputAttributeDescription()
            .setLocation(2)
            .setBinding(0)
            .setFormat(vk::Format::eR32G32Sfloat)
            .setOffset(offsetof(gfx::Vertex, uv)),

            // Цвет
            vk::VertexInputAttributeDescription()
            .setLocation(3)
            .setBinding(0)
            .setFormat(vk::Format::eR32G32B32A32Sfloat)
            .setOffset(offsetof(gfx::Vertex, color))
        };

        // Описываем стадию входных данных
        vk::PipelineVertexInputStateCreateInfo vertex_input_state = {};

        // Входные данные вершин есть у конвейера растеризации
        if (program_type() == gfx::ShaderProgramType::eRasterization){
            vertex_input_state.setVertexBindingDescriptions(vertex_input_bindings);
            vertex_input_state.setVertexAttributeDescriptions(vertex_input_attributes);
        }

        /** 2. Сборка примитивов (для конвейера растеризации) **/

        // Указываем как нужно собирать вершины и используется ли перезапуск примитивов
        // Перезапуск примитивов позволяет останавливать сборку примитива, переходя к следующему при обработке спец-индекса.
        // Спец-индекс для индексов 16 бит - 0xFFFF и 0xFFFFFFFF для 32 бит соответственно.
        vk::PipelineInputAssemblyStateCreateInfo input_assembly_state{};
        input_assembly_state.setTopology(::vk::PrimitiveTopology::eTriangleList);
        input_assembly_state.setPrimitiveRestartEnable(false);

        /** 3. программируемые стадии (shaders) **/
        std::vector<vk::PipelineShaderStageCreateInfo> shader_stages;
        shader_stages.reserve(entry_points.size());
        for (const auto& [stage, name] : entry_points)
        {
            shader_stages.emplace_back(
                vk::PipelineShaderStageCreateInfo()
                    .setStage(stage)
                    .setModule(module)
                    .setPName(name.c_str()));
        }

        /** 4. View-port **/

        // Пространство в стиле OpenGL
        const auto extent = renderer->rendering_resolution();
        const bool gl_style = renderer->config().opengl_compatible;

        // Статическая настройка вью-портов (может быть несколько)
        std::array<vk::Viewport, 1> viewports = {
            vk::Viewport()
            .setX(0.0f)
            .setY(static_cast<float>(gl_style ? extent.height : 0))
            .setWidth(static_cast<float>(extent.width))
            .setHeight(gl_style ? -static_cast<float>(extent.height) : static_cast<float>(extent.height))
            .setMinDepth(0.0f)
            .setMaxDepth(1.0f)
        };

        // Обрезка/ножницы (может быть несколько)
        std::array<vk::Rect2D, 1> scissors = {
            vk::Rect2D()
            .setOffset({0, 0})
            .setExtent(extent)
        };

        // Описываем view-port и обрезку
        vk::PipelineViewportStateCreateInfo viewport_state{};
        viewport_state.setScissors(scissors);
        viewport_state.setViewports(viewports);

        /** 5. Растеризация  **/

        // Основное
        vk::PipelineRasterizationStateCreateInfo rasterizer_state{};
        rasterizer_state.setRasterizerDiscardEnable(false);                  // Не пропускать этап rasterization
        rasterizer_state.setPolygonMode(vk::PolygonMode::eFill);             // Заполнять полигоны цветом
        rasterizer_state.setCullMode(::vk::CullModeFlagBits::eBack);         // Отбрасывание задних (обратных) граней
        rasterizer_state.setFrontFace(::vk::FrontFace::eClockwise);          // Передние грани задаются по часовой стрелке
        rasterizer_state.setLineWidth(1.0f);                                 // Ширина линий (при рисовании линиями)
        rasterizer_state.setDepthClampEnable(false);                         // Ограничивать значения глубины выходящими за диапазон
        rasterizer_state.setDepthBiasEnable(false);                          // Смещение для глубины (полезно в shadow mapping)
        rasterizer_state.setDepthBiasConstantFactor(0.0f);                   // Постоянное смещение (полезно в shadow mapping)
        rasterizer_state.setDepthBiasSlopeFactor(0.0f);                      // Смещение для наклонных пов-тей.
        rasterizer_state.setDepthBiasClamp(0.0f);                            // Ограничить смещение

        // Тест глубины
        vk::PipelineDepthStencilStateCreateInfo depth_stencil_state{};
        depth_stencil_state.setDepthTestEnable(true);                          // Включить тест глубины
        depth_stencil_state.setDepthWriteEnable(true);                         // Включить запись во вложения глубины
        depth_stencil_state.setDepthCompareOp(::vk::CompareOp::eLessOrEqual);  // Сравнение "меньше ли равно"
        depth_stencil_state.setDepthBoundsTestEnable(false);                   // Отбрасывать фрагменты вне диапазона
        depth_stencil_state.setStencilTestEnable(false);                       // Не использовать тест трафарета

        // Multisampling
        vk::PipelineMultisampleStateCreateInfo multisampling_state{};
        multisampling_state.setSampleShadingEnable(false);
        multisampling_state.setRasterizationSamples(::vk::SampleCountFlagBits::e1);
        multisampling_state.setMinSampleShading(1.0f);
        multisampling_state.setAlphaToCoverageEnable(false);
        multisampling_state.setAlphaToOneEnable(false);

        /** 6. Смешивание цветов (прозрачность и наложение)  **/

        // Настройки
        vk::PipelineColorBlendStateCreateInfo color_blending_state{};
        color_blending_state.setLogicOpEnable(false);   // Битовые логические операции отключены

        // Параметры смешивания для цветовых вложений

        // Объявляем хранилище в области видимости функции, чтобы указатель оставался валидным
        std::vector<vk::PipelineColorBlendAttachmentState> attachments_blend;
        static_assert(gfx::kMaxScreenAttachments > 0, "Raster attachment count should be greater than zero");
        static_assert(gfx::kMaxRasterAttachments > 0, "Screen attachment count should be greater than zero");

        // Вложение по умолчанию (без смешивания)
        constexpr auto default_attachment = vk::PipelineColorBlendAttachmentState()
            .setBlendEnable(false)
            .setColorWriteMask(
                vk::ColorComponentFlagBits::eR |
                vk::ColorComponentFlagBits::eG |
                vk::ColorComponentFlagBits::eB |
                vk::ColorComponentFlagBits::eA);

        // Вложения экранных проходов (максимум 2, без смешивания)
        if (program_type() == gfx::ShaderProgramType::eScreenPass)
        {
            attachments_blend.resize(gfx::kMaxScreenAttachments);
            std::fill(std::begin(attachments_blend), std::end(attachments_blend), default_attachment);
        }
        // Вложения прохода растеризации (максимум 5, смешивается только первый)
        else
        {
            attachments_blend.resize(gfx::kMaxRasterAttachments);

            // Основное вложение цвета (смешивается через альфа-канал)
            attachments_blend[0] = vk::PipelineColorBlendAttachmentState()
                    .setBlendEnable(true)
                    .setColorWriteMask(
                        vk::ColorComponentFlagBits::eR |
                        vk::ColorComponentFlagBits::eG |
                        vk::ColorComponentFlagBits::eB |
                        vk::ColorComponentFlagBits::eA)
                    .setColorBlendOp(vk::BlendOp::eAdd)
                    .setSrcColorBlendFactor(vk::BlendFactor::eSrcAlpha)
                    .setDstColorBlendFactor(vk::BlendFactor::eOneMinusSrcAlpha)
                    .setAlphaBlendOp(vk::BlendOp::eAdd)
                    .setSrcAlphaBlendFactor(vk::BlendFactor::eOne)
                    .setDstAlphaBlendFactor(vk::BlendFactor::eZero);

            // Дополнительные вложения цвета (не смешиваются)
            if constexpr (gfx::kMaxRasterAttachments > 1) {
                std::fill(std::begin(attachments_blend) + 1, std::end(attachments_blend), default_attachment);
            }
        }

        color_blending_state.setAttachments(attachments_blend);

        /** 7. Динамические состояния  **/

        // Какие из состояния могут изменяться динамически (посредством команд)
        std::array<vk::DynamicState, 2> dynamic_states{
            vk::DynamicState::eViewport,
            vk::DynamicState::eScissor
        };

        vk::PipelineDynamicStateCreateInfo dynamic_states_info{};
        dynamic_states_info.setDynamicStates(dynamic_states);

        /** 8. Конвейер **/

        // Попытка инициализации графического конвейера
        try
        {
            // Создаем структуру Dynamic Rendering для конвейера
            const auto [color_formats, depth_format, stencil_format] = attachment_formats();
            const auto pipeline_rendering_create_info = vk::PipelineRenderingCreateInfo()
                .setColorAttachmentFormats(color_formats)
                .setDepthAttachmentFormat(depth_format)
                .setStencilAttachmentFormat(stencil_format);

            // Описываем конвейер
            auto info = vk::GraphicsPipelineCreateInfo()
                .setPNext(&pipeline_rendering_create_info)
                .setStages(shader_stages)
                .setPVertexInputState(&vertex_input_state)
                .setPInputAssemblyState(&input_assembly_state)
                .setPViewportState(&viewport_state)
                .setPRasterizationState(&rasterizer_state)
                .setPDepthStencilState(&depth_stencil_state)
                .setPMultisampleState(&multisampling_state)
                .setPColorBlendState(&color_blending_state)
                .setPDynamicState(&dynamic_states_info)
                .setLayout(renderer->vk_uniform_layout(program_type()).vk_pipeline_layout())
                .setRenderPass(VK_NULL_HANDLE)
                .setSubpass(0);

            // Создаем конвейер
            auto result = vd.logical_device().createGraphicsPipelineUnique({},info);

            if (result.result != vk::Result::eSuccess){
                throw std::runtime_error("Failed to create graphics pipeline!");
            }

            vk_pipeline_ = std::move(result.value);
        }
        catch([[maybe_unused]] std::exception& e){
            set_status(Status::eError);
            set_error(Error::eVulkanError);
            RES_LOG_ERROR(error_, e.what());
        }
    }

    void ShaderProgram::init_raytracing_pipeline(
        const vk::ShaderModule& module,
        const std::vector<Data::EntryPointInfo>& entry_points)
    {
        assert(program_type() == gfx::ShaderProgramType::eRaytracing && "Invalid shader program type");

        const auto* renderer = subsystem()->engine()->gfx()->renderer();
        auto& vd = renderer->vk_device();

        try
        {
            // 1. Описание шейдерных стадий
            std::vector<vk::PipelineShaderStageCreateInfo> shader_stages;
            shader_stages.reserve(entry_points.size());

            std::vector<uint32_t> raygen_stages;
            std::vector<uint32_t> miss_stages;
            std::vector<uint32_t> hit_stages;
            std::vector<uint32_t> callable_stages;

            for (size_t i = 0; i < entry_points.size(); ++i)
            {
                shader_stages.push_back(
                    vk::PipelineShaderStageCreateInfo()
                    .setStage(entry_points[i].stage)
                    .setModule(module)
                    .setPName(entry_points[i].name.c_str())
                );

                switch (entry_points[i].stage)
                {
                case vk::ShaderStageFlagBits::eRaygenKHR:
                    raygen_stages.push_back(static_cast<uint32_t>(i));
                    break;
                case vk::ShaderStageFlagBits::eMissKHR:
                    miss_stages.push_back(static_cast<uint32_t>(i));
                    break;
                case vk::ShaderStageFlagBits::eClosestHitKHR:
                    hit_stages.push_back(static_cast<uint32_t>(i));
                    break;
                case vk::ShaderStageFlagBits::eCallableKHR:
                    callable_stages.push_back(static_cast<uint32_t>(i));
                    break;
                default:
                    break;
                }
            }

            if (raygen_stages.empty()) {
                throw std::runtime_error("Ray tracing pipeline requires at least one raygen entry point");
            }

            // 2. Описание шейдерных групп
            // Raygen -> General, Miss -> General, ClosestHit -> Triangles Hit Group
            std::vector<vk::RayTracingShaderGroupCreateInfoKHR> shader_groups;
            shader_groups.reserve(entry_points.size());

            // Внимание! Спецификация Vulkan прямо запрещает помещать несколько шейдеров в одну группу типа eGeneral.
            // Поэтому для каждого Raygen, Miss или Callable шейдера всегда создаётся своя отдельная группа.

            for (const auto stage_idx : raygen_stages)
            {
                shader_groups.push_back(
                    vk::RayTracingShaderGroupCreateInfoKHR()
                    .setType(vk::RayTracingShaderGroupTypeKHR::eGeneral)
                    .setGeneralShader(stage_idx)
                    .setClosestHitShader(vk::ShaderUnusedKHR)
                    .setAnyHitShader(vk::ShaderUnusedKHR)
                    .setIntersectionShader(vk::ShaderUnusedKHR)
                );
            }

            for (const auto stage_idx : miss_stages)
            {
                shader_groups.push_back(
                    vk::RayTracingShaderGroupCreateInfoKHR()
                    .setType(vk::RayTracingShaderGroupTypeKHR::eGeneral)
                    .setGeneralShader(stage_idx)
                    .setClosestHitShader(vk::ShaderUnusedKHR)
                    .setAnyHitShader(vk::ShaderUnusedKHR)
                    .setIntersectionShader(vk::ShaderUnusedKHR)
                );
            }

            for (const auto stage_idx : hit_stages)
            {
                shader_groups.push_back(
                    vk::RayTracingShaderGroupCreateInfoKHR()
                    .setType(vk::RayTracingShaderGroupTypeKHR::eTrianglesHitGroup)
                    .setGeneralShader(vk::ShaderUnusedKHR)
                    .setClosestHitShader(stage_idx)
                    .setAnyHitShader(vk::ShaderUnusedKHR)
                    .setIntersectionShader(vk::ShaderUnusedKHR)
                );
            }

            for (const auto stage_idx : callable_stages)
            {
                shader_groups.push_back(
                    vk::RayTracingShaderGroupCreateInfoKHR()
                    .setType(vk::RayTracingShaderGroupTypeKHR::eGeneral)
                    .setGeneralShader(stage_idx)
                    .setClosestHitShader(vk::ShaderUnusedKHR)
                    .setAnyHitShader(vk::ShaderUnusedKHR)
                    .setIntersectionShader(vk::ShaderUnusedKHR)
                );
            }

            // 3. Создание конвейера трассировки лучей
            const auto properties2 = vd.physical_device().getProperties2<
                vk::PhysicalDeviceProperties2,
                vk::PhysicalDeviceRayTracingPipelinePropertiesKHR
            >();
            const auto& rt_props = properties2.get<vk::PhysicalDeviceRayTracingPipelinePropertiesKHR>();
            constexpr uint32_t kDefaultMaxRayRecursionDepth = 2;

            if (rt_props.maxRayRecursionDepth < kDefaultMaxRayRecursionDepth)
            {
                throw std::runtime_error("Ray tracing pipeline requires a recursion depth of at least two");
            }

            auto pipeline_info = vk::RayTracingPipelineCreateInfoKHR()
                .setStages(shader_stages)
                .setGroups(shader_groups)
                .setMaxPipelineRayRecursionDepth(kDefaultMaxRayRecursionDepth)
                .setLayout(renderer->vk_uniform_layout(program_type()).vk_pipeline_layout());

            auto result = vd.logical_device().createRayTracingPipelineKHR(
                nullptr, nullptr, pipeline_info, nullptr, renderer->vk_loader()
            );

            if (result.result != vk::Result::eSuccess) {
                throw std::runtime_error("Failed to create ray tracing pipeline!");
            }

            vk_pipeline_ = vk::UniquePipeline(result.value, {vd.logical_device()});

            // 4. Свойства трассировки физического устройства (размеры хэндлов и выравнивания)

            const uint32_t handle_size = rt_props.shaderGroupHandleSize;
            const uint32_t handle_alignment = rt_props.shaderGroupHandleAlignment;
            const uint32_t base_alignment = rt_props.shaderGroupBaseAlignment;

            // 5. Получение хэндлов шейдерных групп
            const auto group_count = static_cast<uint32_t>(shader_groups.size());
            const uint32_t handles_data_size = group_count * handle_size;
            std::vector<uint8_t> handles(handles_data_size);

            const auto handles_result = vd.logical_device().getRayTracingShaderGroupHandlesKHR(
                *vk_pipeline_,
                0,
                group_count,
                handles_data_size,
                handles.data(),
                renderer->vk_loader()
            );

            if (handles_result != vk::Result::eSuccess) {
                throw std::runtime_error("Failed to retrieve ray tracing shader group handles");
            }

            // 6. Расчет структуры и смещений в SBT (Shader Binding Table)
            const auto raygen_count = static_cast<uint32_t>(raygen_stages.size());
            const auto miss_count = static_cast<uint32_t>(miss_stages.size());
            const auto hit_count = static_cast<uint32_t>(hit_stages.size());
            const auto callable_count = static_cast<uint32_t>(callable_stages.size());

            // Для raygen: stride должен быть равен size
            const vk::DeviceSize raygen_stride = raygen_count > 0 ? gfx::size_align(handle_size, base_alignment) : 0;
            const vk::DeviceSize raygen_size = raygen_stride;
            const vk::DeviceSize raygen_offset = 0;

            const vk::DeviceSize miss_offset = gfx::size_align(raygen_offset + raygen_size, base_alignment);
            const vk::DeviceSize miss_stride = miss_count > 0 ? gfx::size_align(handle_size, handle_alignment) : 0;
            const vk::DeviceSize miss_size = miss_count > 0 ? gfx::size_align(miss_count * miss_stride, base_alignment) : 0;

            const vk::DeviceSize hit_offset = gfx::size_align(miss_offset + miss_size, base_alignment);
            const vk::DeviceSize hit_stride = hit_count > 0 ? gfx::size_align(handle_size, handle_alignment) : 0;
            const vk::DeviceSize hit_size = hit_count > 0 ? gfx::size_align(hit_count * hit_stride, base_alignment) : 0;

            const vk::DeviceSize callable_offset = gfx::size_align(hit_offset + hit_size, base_alignment);
            const vk::DeviceSize callable_stride = callable_count > 0 ? gfx::size_align(handle_size, handle_alignment) : 0;
            const vk::DeviceSize callable_size = callable_count > 0 ? gfx::size_align(callable_count * callable_stride, base_alignment) : 0;

            const vk::DeviceSize total_sbt_size = callable_offset + callable_size;

            // 7. Создание буфера SBT
            sbt_buffer_ = std::make_unique<vk::utils::Buffer>(
                &vd,
                total_sbt_size,
                vk::BufferUsageFlagBits::eShaderBindingTableKHR | vk::BufferUsageFlagBits::eShaderDeviceAddress,
                vk::MemoryPropertyFlagBits::eHostVisible | vk::MemoryPropertyFlagBits::eHostCoherent
            );

            // 8. Копирование дескрипторов шейдерных групп в буфер SBT с учетом шагов и смещений
            auto* sbt_ptr = static_cast<uint8_t*>(sbt_buffer_->map_unsafe());
            uint32_t handle_idx = 0;

            for (uint32_t i = 0; i < raygen_count; ++i)
            {
                std::memcpy(sbt_ptr + raygen_offset + i * raygen_stride,
                            handles.data() + handle_idx * handle_size,
                            handle_size);
                ++handle_idx;
            }

            for (uint32_t i = 0; i < miss_count; ++i)
            {
                std::memcpy(sbt_ptr + miss_offset + i * miss_stride,
                            handles.data() + handle_idx * handle_size,
                            handle_size);
                ++handle_idx;
            }

            for (uint32_t i = 0; i < hit_count; ++i)
            {
                std::memcpy(sbt_ptr + hit_offset + i * hit_stride,
                            handles.data() + handle_idx * handle_size,
                            handle_size);
                ++handle_idx;
            }

            for (uint32_t i = 0; i < callable_count; ++i)
            {
                std::memcpy(sbt_ptr + callable_offset + i * callable_stride,
                            handles.data() + handle_idx * handle_size,
                            handle_size);
                ++handle_idx;
            }

            sbt_buffer_->unmap_unsafe();

            // 9. Настройка регионов SBT для передачи в диспетчер трассировки
            const auto sbt_address = sbt_buffer_->device_address();

            if (raygen_count > 0)
            {
                sbt_raygen_region_ = vk::StridedDeviceAddressRegionKHR()
                    .setDeviceAddress(sbt_address + raygen_offset)
                    .setStride(raygen_stride)
                    .setSize(raygen_size);
            }
            else
            {
                sbt_raygen_region_ = vk::StridedDeviceAddressRegionKHR();
            }

            if (miss_count > 0)
            {
                sbt_miss_region_ = vk::StridedDeviceAddressRegionKHR()
                    .setDeviceAddress(sbt_address + miss_offset)
                    .setStride(miss_stride)
                    .setSize(miss_size);
            }
            else
            {
                sbt_miss_region_ = vk::StridedDeviceAddressRegionKHR();
            }

            if (hit_count > 0)
            {
                sbt_hit_region_ = vk::StridedDeviceAddressRegionKHR()
                    .setDeviceAddress(sbt_address + hit_offset)
                    .setStride(hit_stride)
                    .setSize(hit_size);
            }
            else
            {
                sbt_hit_region_ = vk::StridedDeviceAddressRegionKHR();
            }

            if (callable_count > 0)
            {
                sbt_callable_region_ = vk::StridedDeviceAddressRegionKHR()
                    .setDeviceAddress(sbt_address + callable_offset)
                    .setStride(callable_stride)
                    .setSize(callable_size);
            }
            else
            {
                sbt_callable_region_ = vk::StridedDeviceAddressRegionKHR();
            }
        }
        catch (const std::exception& e)
        {
            set_status(Status::eError);
            set_error(Error::eVulkanError);
            RES_LOG_ERROR(error_, e.what());
            throw;
        }
    }

    void ShaderProgram::init_compute_pipeline(
        [[maybe_unused]] const vk::ShaderModule& module,
        [[maybe_unused]] const std::vector<Data::EntryPointInfo>& entry_points)
    {
        // TODO: Implement
    }

    ShaderProgram::RenderingAttachmentFormatInfo ShaderProgram::attachment_formats() const
    {
        RenderingAttachmentFormatInfo formats = {};

        // Описываем вложения с которыми будет работать конвейер в зависимости от типа шейдерной программы
        switch (program_type())
        {
            case gfx::ShaderProgramType::eRasterization:
            {
                // Цветовые вложения
                formats.color_formats.resize(gfx::kMaxRasterAttachments);
                std::fill(formats.color_formats.begin(), formats.color_formats.end(), engine()->gfx()->config().offscreen_color_format);

                // Одно вложение глубины
                formats.depth_format = engine()->gfx()->config().offscreen_depth_format;
                break;
            }
            case gfx::ShaderProgramType::eScreenPass:
            {
                // 1 цветовое вложение (внутренний цветовой формат)
                formats.color_formats.resize(gfx::kMaxScreenAttachments);
                std::fill(formats.color_formats.begin(), formats.color_formats.end(), engine()->gfx()->config().offscreen_color_format);
                break;
            }
            default: {
                break;
            }
        }

        return formats;
    }
}
