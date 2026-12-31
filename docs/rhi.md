# PocketScene RHI — архитектура и контракты

**31 декабря 2026 · C++20 · Android · Vulkan 1.1 и OpenGL ES 3.0**

Здесь собраны принятые решения по устройству RHI PocketScene,
причины выбора, ограничения и примеры. Сигнатуры на C++ иллюстрируют контракт.
Имена вспомогательных типов и точные перегрузки можно уточнить при реализации.
В конце перечислены вопросы, которые ещё требуют решения или измерения.

**Состояние этапов 1–9.** [Публичные заголовки](../renderer/include/pocketscene/rhi/)
описывают работающий путь от CreateDevice до Present. Auto проверяет Vulkan 1.1
и при необходимости запускает OpenGL ES 3.0. Metal исключён.
Android, хостовые тесты и Preview используют один и тот же Device.

Сцена Preview использует эти интерфейсы на Android и в offscreen-тестах.
Поддерживаются отдельный G-buffer, forward, HDR/LDR и три диагностических
канала. Помимо процедурного демо доступен [импорт моделей glTF 2.0](rendering-architecture.md#17-соответствие-текущему-прототипу). Физический телефон
с Vulkan Shader Objects для проверки не был доступен. Раздел 13 отделяет
проверенное поведение от целевых контрактов и перечисляет ограничения.

[Сценарии разработки и воспроизведение ошибок](rhi-scenarios.md) охватывают
загрузку материалов, изменение размера окна, кадры в полёте и интеграцию с Inspector.

## Навигация

- [1. Границы и решения](#scope)
- [2. Устройство, возможности и ошибки](#device)
- [3. Владение, зависимости и память](#ownership)
- [4. Изображения, представления и семплеры](#images)
- [5. Запись, отправка и завершение](#commands)
- [6. Барьеры и откат состояния](#barriers)
- [7. Обмен данными с GPU](#transfers)
- [8. Шейдеры, layouts и descriptors](#shaders)
- [9. Проходы и динамическое состояние](#rendering)
- [10. Forward, G-buffer и Reverse-Z](#frame)
- [11. Android и Swapchain](#presentation)
- [12. Диагностика и Tracy](#debug)
- [13. Миграция, проверки и открытые детали](#migration)

<a id="scope"></a>
## 1. Границы и решения

RHI даёт рендереру явный контроль над записью, порядком проходов, привязками
ресурсов и барьерами. Backend отвечает за конкретные API-вызовы, память,
синхронизацию очереди и безопасное освобождение нативных объектов.

```text
Kotlin / Compose / SurfaceView
        ↓ JNI, события и данные
Native viewer → RenderView → SceneRenderer → passes
        ↓                                       ↓
явный владелец Device                  CommandBuffer
        ├── Swapchain для текущего окна         │
        ├── ресурсы и offscreen-цели             │
        └── Submit ◀────────────────────────────┘
               ├── Vulkan 1.1 + RenderPass и VkPipeline
               └── GLES 3.0 + кеш GL programs
```

В первой версии один runtime, один активный RenderView, одно открытое представление
модели, один render thread и одна graphics queue. У модели может быть несколько
частей, материалов и размещений. Нужны независимые offscreen-команды для превью,
загрузок и compute. Benchmark на 1000 размещений остаётся задачей рендерера.
RHI не знает про glTF, HTTP, аннотации, идентификаторы моделей, World или RID.
Отдельного глобального singleton нет. Публичные типы живут в `pocketscene::rhi`.

| Решение | Почему |
| --- | --- |
| Виртуальные интерфейсы Device, Swapchain, CommandBuffer и каждого ресурса | Оба backend реализуют один контракт. Вызовы GL и Vulkan локализованы в своих модулях |
| Независимый CommandBuffer | Загрузка, readback, compute и offscreen работают без окна и обязательного BeginFrame |
| Одна отправка записи, повторное использование памяти внутри backend | Renderer не управляет сбросом пулов и ожиданием fences |
| Внутренний кеш пайплайнов | Нет публичных GraphicsPipeline и ComputePipeline. PipelineLayout описывает только интерфейс ресурсов |
| Базовый Vulkan 1.1 | Классические проходы, барьеры и отправка команд. Shader Objects оставлены для отдельной тестовой сборки |
| Разные способы записи | Vulkan сразу кодирует нативные команды. Только GLES хранит линейный поток до Submit |
| Нет публичных очередей, CommandPool, MemoryPool, DeviceMemory, Fence, Semaphore и Submission | Одной очереди достаточно. Приложение получает статус отправки и callbacks |
| Один источник GLSL 450 | Компиляция, преобразование и reflection выполняются при сборке |

**Что берём из Rakurs.** В дереве `i/Engine3D/RHI` полезны виртуальные ресурсы,
`RHICommandBuffer.hpp` с attachments в BeginRendering и `RHICommon.hpp` с плоским
состоянием. В реализации изучены `Window.cpp`, `VulkanCommandPool.cpp`,
`VulkanCommandBuffer.cpp`, `RenderBarriers.h`, `ZPrepass.cpp`, `ForwardPass.cpp`
и `Profiling.h`. Переносим группировку барьеров, подготовку масок, сравнение
состояний, Reverse-Z и схему профилирования. У нас пулы скрыты, сравнение
состояний выполняет CommandBuffer, ресурсы удерживаются ссылками. Глобальный
bindless heap, обязательные GPU addresses, универсальный render graph,
параллельная запись и отдельные transfer/compute queues в первую версию не входят.

<a id="device"></a>
## 2. Устройство, возможности и ошибки

```cpp
enum class Backend { Auto, Vulkan, OpenGLES };
enum class DeviceStatus { Ready, Lost, ShuttingDown };
enum class DebugMode { Disabled, Debug, Validation };
enum class LogLevel { Trace, Info, Warning, Error };
enum class LogSource { RHI, Vulkan, OpenGLES, Validation };
using LogCallback = void (*)(LogLevel, LogSource, std::string_view);

struct DeviceDesc {
    Backend backend = Backend::Auto;
    uint32_t framesInFlight = 2;
    DebugMode debug = DebugMode::Disabled;
    LogCallback logCallback = nullptr;
    std::span<const std::byte> pipelineCacheData{};
};

std::unique_ptr<Device> CreateDevice(const DeviceDesc&) noexcept;
```

Штатная сборка запрашивает Vulkan 1.1. До создания логического устройства
проверяем очередь и [обязательные расширения](rhi-extensions.md), включая
imageless framebuffer, контроль компиляции и обратную связь драйвера.
Для экрана дополнительно требуется WSI. Отсутствие оптимизаций не блокирует Vulkan.

### Кеши Vulkan

Устройство владеет кешами готовых графических и вычислительных пайплайнов,
проходов и imageless framebuffer. Команда удерживает использованные объекты
до завершения GPU. Уничтожение шейдера или его layout инвалидирует связанные
пайплайны. TrimMemory удаляет неиспользуемые записи.

При поддержке быстрой линковки Vulkan кеширует две части графического
пайплайна. Первая объединяет vertex input и стадии до растеризации, вторая
объединяет фрагментный шейдер и вывод. Связанный пайплайн удерживает обе
библиотеки до своего уничтожения, в том числе при вызове TrimMemory между
записью и Submit.

При каждом draw вычисляем хеш нормализованного ключа по шейдерам, layout,
состоянию, vertex input и совместимости прохода. Исключаем динамические
и неактивные параметры. Коллизии разрешаем полным сравнением. При промахе
сначала запрещаем драйверу компиляцию. При VK_PIPELINE_COMPILE_REQUIRED_EXT
повторяем создание синхронно без запрета. Собираем валидные данные feedback
для Tracy. Потока компиляции, пропуска draw и подмены материала нет.

Отдельный VkPipelineCache хранит данные драйвера. Приложение передаёт байты
через DeviceDesc только на время CreateDevice. GetDesc не хранит заимствованный
span. Несовместимый заголовок или отказ драйвера при загрузке ведёт к созданию
пустого кеша. Приложение получает снимок на render thread через
`bool GetPipelineCacheData(std::vector<std::byte>&) const noexcept`.
GLES возвращает false. Приложение отвечает за файловую систему, целостность,
версионирование, ограничение размера и момент сохранения. Передавать можно
только целый снимок драйвера из доверенного локального хранилища.

В Android [PipelineCacheFile](../android/app/src/main/java/dev/pocketscene/app/rendering/PipelineCacheFile.kt)
хранит снимок в `codeCacheDir/pocketscene-vulkan.bin` через AtomicFile.
Заголовок приложения содержит версию формата, размер данных и CRC32.
Лимит данных драйвера равен 16 МиБ. Приложение читает файл при открытии
сессии и сохраняет снимок при паузе или отсоединении поверхности, если
после предыдущего сохранения показало кадр Vulkan. Отсутствующий,
повреждённый или слишком большой файл пропускается.

RenderPass учитывает форматы, samples, resolve, load/store и layouts.
Imageless framebuffer учитывает совместимый проход, размеры и параметры
изображений без ссылок на ImageView. Фактические views передаются в начале
прохода и удерживаются записью команд. Обычных Vulkan framebuffer с фиксированными
views в основной сборке нет.

При отсутствии необходимой функциональности Auto освобождает частично созданный
backend, сообщает причину и пробует GLES 3.0. Явный выбор API исключает тихое
переключение. Неподдерживаемая конфигурация даёт пустой результат и диагностику
`Unsupported`. Смена backend у живого устройства требует пересоздания ресурсов.
GLES 3.1+ позволяет включить дополнительные пути, включая compute.

У Android-приложения minSdk 24. Отдельная конфигурация CMake
`-DPOCKETSCENE_TEST_SHADER_OBJECTS=ON` проверяет реальную поддержку
`VK_EXT_shader_object` и `VK_KHR_dynamic_rendering` с зависимостями на Vulkan 1.1.
Для графических Shader Objects спецификация требует
[начинать проход через Dynamic Rendering](https://docs.vulkan.org/refpages/latest/refpages/source/vkCmdDraw.html#VUID-vkCmdDraw-None-08876).
В обеих конфигурациях синхронизация классическая.

### Возможности, которые видит renderer

[Профиль Android и расширения](rhi-extensions.md) описывает AVP 2022, доступные флаги,
условия выбора Vulkan и условия эксперимента с Fragment Density Map.

```cpp
DeviceStatus GetStatus() const noexcept;
const DeviceInfo& GetInfo() const noexcept;
const DeviceLimits& GetLimits() const noexcept;
bool SupportsExtension(Extension ext) const noexcept;
bool SupportsExtensions(std::initializer_list<Extension> all) const noexcept;
const FormatProperties& GetFormatProperties(Format format) const noexcept;
bool SupportsImage(const ImageDesc& desc) const noexcept;
MemoryStats GetMemoryStats() const noexcept;
void TrimMemory() noexcept;
```

| Запрос | Результат и применение |
| --- | --- |
| `DeviceStatus` | Состояние устройства на render thread. Ready при нормальной работе, Lost после обнаружения потери, ShuttingDown при закрытии |
| `DeviceInfo` | Выбранный backend, GPU, vendor, версии API и драйвера, доступные device/vendor IDs |
| `DeviceLimits` | Размеры 2D/3D и число layers, color attachments, vertex inputs, диапазоны и выравнивания UBO/SSBO, предел push constants, anisotropy, compute limits |
| `Extension` | Логическая возможность, которую можно использовать на созданном Device |
| `FormatProperties` | Маски usage и sample counts, фильтрация, blending, blit source/destination |
| `SupportsImage` | Проверка всей комбинации типа, extent, формата, usage, mips, layers и samples. Не гарантирует наличие свободной памяти |
| `MemoryStats` | Изменяемые показатели памяти, отдельно от неизменяемых возможностей |

`Extension` заменяет отдельные булевы `DeviceFeatures`. Backend один раз формирует
битовую маску доступных возможностей с учётом реально включённых features.
Запрос группы возвращает true, если доступны все. Одно значение может
соответствовать core API, одному расширению или их сочетанию. Начинаем с того,
что реально использует код. Не обещаем функцию до появления реализации.

| Примеры Extension | Что проверяем |
| --- | --- |
| `ComputeShader`, `StorageBuffer`, `StorageImage` | Допустимость dispatch и соответствующих привязок, отдельно проверяем формат |
| `NonSolidFill`, `SamplerAnisotropy` | Проверки растеризации и фильтрации. Раздельное смешивание пока не задаётся в RenderingState |
| `TextureView` | Независимые sampled views поддиапазонов. Базовый ImageView есть всегда |
| `TextureCompressionETC2`, `TextureCompressionASTC` | Семейства форматов текстур |
| `MemoryBudget`, `DebugUtils`, `TimestampQueries` | Статистика, диагностика и GPU-профилирование |
| `SwapchainMaintenance` | Возможности вывода. Параметры конкретного окна уточняются при создании swapchain |

Renderer выбирает качество по возможностям, бюджету и измерениям. Запрошенное
и фактическое качество хранятся раздельно, включая причину выбора LDR вместо HDR.

### Ошибки

Публичные операции RHI не выпускают C++-исключения. Backend перехватывает
их внутри, очищает частично созданные объекты и сообщает диагностический контекст.
Один `noexcept` без перехвата недостаточен. Общий обработчик фабрик допустим.

| Ситуация | Реакция |
| --- | --- |
| Не создан Device, ресурс, view или CommandBuffer | Пустая владеющая ссылка, запись в лог. При неудаче Map возвращается nullptr |
| Невалидная запись, OOM внутри void-команды | Сохранить первую причину, перевести запись в Invalid, последующие команды пропустить. Submit отклоняет её |
| Submit | `Success / InvalidCommandBuffer / OutOfMemory / DeviceLost / Error` |
| Acquire, Resize, Present | Статус поверхности рассматривается отдельно в разделе 11 |
| Работа завершилась или была отменена | `Success / Cancelled / DeviceLost / Error` в callback |
| Неверное использование API | Validation даёт подробности, в отладке допустим assert. Базовые проверки границ, доступности устройства и безопасности действуют всегда |

После пустого результата фабрики или ошибки записи renderer может проверить
`device->GetStatus()`. При Lost Android пересоздаёт устройство и восстанавливает
Preview из CPU-кеша. Обычный отказ выделения и ошибки параметров сохраняют
Ready. При закрытии новые записи не принимаются. Статус читается только пока
действителен Device, включая обработчики завершения при закрытии.

Статус успешной отправки означает принятие работы. Его недостаточно для
чтения результата CPU или освобождения ресурсов presentation.

<a id="ownership"></a>
## 3. Владение, зависимости и память

```text
RefCounted
└── Resource
    ├── Buffer
    ├── Image
    ├── ImageView
    ├── Sampler
    ├── Shader
    ├── DescriptorSetLayout
    ├── DescriptorSet
    └── PipelineLayout

Device, Swapchain и CommandBuffer имеют уникальных владельцев.
SwapchainFrame передаётся перемещением.
```

`Ref<T>` — копируемая intrusive-ссылка. Счётчик живёт в `RefCounted`, копирование
удерживает объект, перемещение передаёт ссылку, `Reset()` и деструктор отпускают.
Копирование самого ресурса запрещено. Последняя ссылка инициирует безопасное
освобождение на потоке устройства. Worker может отпустить последний Ref.
В таком случае объект попадает в очередь без дополнительного выделения памяти.
Render thread разбирает её в `CollectCompleted()`, `TrimMemory()` или при закрытии.
После закрытия устройства оставшиеся CPU-обёртки можно освободить с любого
потока. Создание ресурсов, маппинг и поиск views остаются на render thread.

Объект принадлежит одному поколению Device. Ресурсы от другого или закрытого
устройства отклоняются. При shutdown закрываем приём работы, отменяем активные
записи, завершаем или безопасно прекращаем принятые операции, выдаём callbacks,
закрываем presentation и нативные ресурсы до уничтожения родительского device.
Оставшаяся CPU-ссылка не должна обращаться к уничтоженному backend. При device
loss восстанавливаем логические assets из локального источника, старые GPU-объекты
повторно не используем.

### ResourceDependencies по композиции

Обязательные зависимости хранятся непосредственно в типах. `ImageView` удерживает
`Image`, `DescriptorSet` удерживает layout и привязанные ресурсы, `Shader` удерживает
`PipelineLayout`, тот удерживает layouts наборов. Для произвольных групп используем
отдельный контейнер только у объектов, которым он нужен.

```cpp
class ResourceDependencies {
public:
    [[nodiscard]] bool Add(Ref<Resource> resource) noexcept;
    void Remove(const Resource& resource);
    template<class Predicate> void RemoveIf(Predicate predicate);
    void Clear() noexcept;
    bool Contains(const Resource& resource) const noexcept;
    size_t Size() const noexcept;
    bool Empty() const noexcept;
};
```

```cpp
if (!modelResources.Add(vertices) || !modelResources.Add(albedo)) return;
modelResources.RemoveIf([&](const Resource& r) {
    return cache.IsCold(r, currentFrame);
});
modelResources.Clear();
```

Clear и деструктор отпускают все ссылки **этой группы**. Если текстура нужна
другой модели, она остаётся жива. Если буфер записан в команду, его удерживает
CommandBuffer до завершения GPU и callbacks. Принудительной инвалидации
пользовательских Ref при очистке группы нет. Стратегия вытеснения принадлежит
кешу. Изолированное чтение refcount не даёт гарантии отсутствия других читателей.
Циклы сильного владения исключаем. Внутренний набор зависимостей записи закрыт
от произвольной очистки вызывающим кодом.

### Resource и Allocation

```text
CommandBuffer → DescriptorSet → ImageView → Image → Allocation ─┐
CommandBuffer → Buffer → Allocation ────────────────────────────┴→ MemoryBlock
```

Resource даёт типизированный доступ к GPU-объекту. Backend управляет его
памятью. Несколько размещений могут делить совместимый блок. После последнего
использования освобождается диапазон, сам блок может остаться у allocator.
Vulkan использует VMA. GLES делегирует размещение драйверу. Внешние изображения
swapchain принадлежат системе вывода. Приложение не выделяет для них память.

Публичного MemoryPool и жёстких квот по классам assets нет. Соотношение геометрии
и текстур меняется от модели к модели. На мобильной UMA всё равно важны
выравнивание, CPU-доступ, кеширование и когерентность.

| MemoryUsage для Buffer | Намерение |
| --- | --- |
| `Auto` | Backend выбирает по usage и способу инициализации |
| `GpuOnly` | Статические данные. Прямой Map не гарантирован |
| `CpuToGpu` | Частые записи, uniforms, staging |
| `GpuToCpu` | Readback после GPU completion |

`BufferDesc` задаёт размер в байтах, битовую маску `BufferUsage` и `MemoryUsage`.
Назначения включают Vertex, Index, Uniform, Storage, TransferSrc и TransferDst.
Отдельно проверяем диапазон смещений и alignment при привязке.

```cpp
auto vertices = device->CreateBuffer({
    .size = vertexBytes,
    .usage = BufferUsage::Vertex | BufferUsage::TransferDst,
    .memory = MemoryUsage::GpuOnly
});
if (!vertices) return;
```

У Image размещение определяется ImageUsage. `MemoryStats` содержит
`allocatedBytes`, `usedBytes`, `bufferBytes`, `imageBytes` и опциональный
`budgetBytes`. Различаем зарезервированные блоки и занятые диапазоны. На GLES
размер оцениваем по формату, блокам сжатия, mips, слоям и MSAA. Для этой
оценки `allocatedBytes` и `usedBytes` совпадают. Vulkan получает статистику
блоков из VMA и суммарный бюджет локальных куч при наличии `VK_EXT_memory_budget`.
`TrimMemory()` собирает отложенные удаления. Когда буферов и изображений уже
нет, Vulkan пересоздаёт allocator для возврата последних пустых блоков.
Решения об уменьшении render scale и выгрузке моделей принимает renderer.

<a id="images"></a>
## 4. Изображения, представления и семплеры

В RHI используем `Image`. На уровне материала `Texture` может объединять Image,
ImageView и Sampler. Отдельный Sampler определяет min/mag/mip filtering, адресацию
и при наличии поддержки anisotropy. Он не меняет содержимое Image.

```cpp
enum class ImageType { Image2D, Image2DArray, Image3D, Cube };
enum class SampleCount : uint32_t { X1 = 1, X2 = 2, X4 = 4, X8 = 8 };

struct ImageDesc {
    ImageType type = ImageType::Image2D;
    Format format = Format::RGBA8Unorm;
    Extent3D extent = {1, 1, 1};
    uint32_t mipLevels = 1;
    uint32_t arrayLayers = 1;
    SampleCount samples = SampleCount::X1;
    ImageUsage usage = ImageUsage::Sampled;
};

struct ImageSubresourceRange {
    ImageAspect aspect = ImageAspect::Auto;
    uint32_t baseMipLevel = 0;
    uint32_t mipLevelCount = RemainingMipLevels;
    uint32_t baseArrayLayer = 0;
    uint32_t arrayLayerCount = RemainingArrayLayers;
};

struct ImageViewDesc {
    ImageViewType type = ImageViewType::Auto;
    Format format = Format::Undefined;
    ImageSubresourceRange range = {};
};
```

`ImageUsage` объединяет `Sampled`, `Storage`, `ColorAttachment`,
`DepthStencilAttachment`, `TransferSrc`, `TransferDst` и `TransientAttachment`.
Для transient запрашиваем только совместимые операции. Содержимое, нужное
следующему проходу для sampling или readback, сохраняем в подходящем изображении.
При создании проверяем размеры, mips, layers, samples, совместимость типа и
формата. Cube имеет шесть квадратных граней, 3D использует глубину extent.
`ImageSubresourceRange` общий для views и barriers.

### Отдельный класс ImageView и ленивый кеш

```cpp
auto full = image->GetView();
auto face = cube->GetView({
    .type = ImageViewType::Image2D,
    .range = {
        .baseMipLevel = 2, .mipLevelCount = 1,
        .baseArrayLayer = 3, .arrayLayerCount = 1
    }
});
```

1. `CreateImage` создаёт хранилище. Для transfer-only изображения `GetView`
   возвращает пустую ссылку. Копирование использует само изображение.
2. `GetView(desc = {})` нормализует Auto, унаследованный формат и оставшиеся
   уровни, валидирует совместимость, возвращает `Ref<ImageView>` или пустую ссылку.
   `GetExtent()` у view учитывает базовый mip. `GetImage()` даёт исходное изображение.
3. Полный default view ищем отдельно. Остальные views связаны в список без
   отдельной аллокации. Ключ включает тип, формат, aspect и нормализованный диапазон.
4. ImageView сильно удерживает Image. Кеш в Image хранит невладеющие записи.
   Последний владелец view удаляет запись до освобождения объекта. Повторный
   запрос после этого вправе создать новый view. `TryRetain` увеличивает только
   ненулевой счётчик. Это исключает возврат view, уже ожидающего удаления после
   освобождения последней ссылки на worker.

| Операция | Объект |
| --- | --- |
| Upload, copy, blit, переходы, mip generation | Image и регион или диапазон |
| Sampled и storage bindings | ImageView, для семплирования также Sampler |
| Color, depth, stencil, resolve | ImageView нужного уровня и слоя |

GLES 3.0 может использовать логический view и выбрать mip, слой или грань при
подключении к FBO. Для обычного sampling гарантируем полное совместимое
представление. Независимые sampled views поддиапазонов и переопределение
формата требуют специальной поддержки. Изменение глобального base mip общей
текстуры не даёт изоляции между двумя привязками. Неподдерживаемый случай
отклоняем с диагностикой.

### Форматы-кандидаты

| Группа | Форматы | Применение |
| --- | --- | --- |
| UNORM и sRGB | R8, RG8, RGBA8, RGBA8Srgb, BGRA8, BGRA8Srgb | AO, параметры материала, LDR, albedo, presentation |
| Float | R16F, RG16F, RGBA16F, R32F, RG32F, RGBA32F | Нормали, HDR, результаты вычислений |
| Integer | R32Uint | Object ID, целочисленная очистка |
| Depth/stencil | Depth16, Depth24, Depth32Float, Depth24Stencil8 | Reverse-Z, тени, маски |
| Сжатые | ETC2 RGB/RGBA, ASTC 4×4 и 6×6 | Подготовленные assets с готовыми mip levels |

Доступность определяется для конкретного использования. `VertexFormat` остаётся
отдельным. Для shaders и clear values различаем float, signed и unsigned integer.

<a id="commands"></a>
## 5. Запись, отправка и завершение

```text
CreateCommandBuffer → Initial → Begin → Recording → End → Executable
                                            │                  │
                                         Invalid           Submit(move)
                                            │                  ↓
                                    отмена / ошибка         Pending
                                            │                  ↓
                                            └──────→ callbacks → recycle
```

Создание, запись, отправка и уничтожение живого `CommandBuffer` выполняются
на render thread. Отмена вызывает callbacks синхронно. В Debug уничтожение
с другого потока останавливает программу на assert до отката состояния.
Worker может отпустить последний `Ref<Resource>`, а запрос отмены записи передаёт
на render thread.

Одноразовая запись имеет уникального владельца. `Device::Submit(std::move(cmd))`
забирает его и для offscreen, и при ошибке. Экранная перегрузка получает также
приобретённый `SwapchainFrame&`. Публичных Reset, replay и вторичных буферов нет.
Отмена до отправки не запускает GPU-команды. После отправки запись нельзя
менять. Все области Begin/End должны быть сбалансированы.

```cpp
auto cmd = device->CreateCommandBuffer();
if (!cmd) return;
cmd->Begin();
RecordOffscreenPasses(*cmd);
cmd->End();
const auto status = device->Submit(std::move(cmd));
```

Draw требует активного прохода, совместимых стадий, vertex input, состояния,
привязок и диапазонов буферов. DrawIndexed дополнительно требует index buffer.
Dispatch, transfer и обычные переходы располагаются вне rendering scope.
Нельзя одновременно читать и записывать один пересекающийся диапазон
attachment без специально определённого режима. Один CommandBuffer может
содержать весь кадр. Отдельный буфер на каждый pass не требуется.

### Два способа записи

**Vulkan.** Кодируем `vkCmd*` непосредственно в нативный command buffer.
Begin и End сообщают ошибки через состояние записи. Нет общего потока
промежуточных команд для повторной трансляции на Submit.

**GLES.** До Submit draw, clear, dispatch и copy только записываются. Линейный
`CommandStream` — переиспользуемый массив байтов с типом команды и выровненным
payload. В записи известного типа помещаются скаляры, offsets и заимствованные
указатели на удержанные объекты. Длина переменных данных и выравнивание
проверяются при записи и чтении. При росте массива внутренние ссылки на его
данные задаются смещениями. Не сохраняем сырые адреса пользовательских массивов
и не копируем байтами владеющие C++-объекты.

```text
BeginRendering [attachments, area]
SetRenderingState [изменения]
BindShaders → BindDescriptorSet → BindVertexBuffer → BindIndexBuffer
PushConstants [size, bytes] → DrawIndexed [count, instances, first, offset]
EndRendering
```

Для каждой команды нет отдельного `std::function`, `std::variant` или heap
allocation. Callbacks хранятся отдельно. Submit декодирует поток в GL-вызовы
на потоке с текущим контекстом. После исполнения GL-вызовов байты потока
можно использовать повторно, когда на них больше нет ссылок. GPU-ресурсы
и читаемые GPU диапазоны staging удерживаются дольше. Immediate execution
в ходе записи помешал бы отмене и независимым записям.

Пример схемы записи для GLES. Заголовок и формат payload остаются внутренними.
Вспомогательный `Write` проверяет размер и возвращает false при OOM.

```cpp
struct DrawCommand {
    uint32_t vertexCount, instanceCount, firstVertex;
};
void GLESCommandBuffer::Draw(uint32_t count, uint32_t instances,
                             uint32_t first) noexcept {
    if (!CheckDraw(count, instances, first)) return;
    if (!stream_.Write(CommandType::Draw, DrawCommand{count, instances, first})) {
        MarkInvalid(ErrorCode::OutOfMemory);
    }
}
```

### Command pools и кадры в полёте

По умолчанию два слота, опционально три. Третий слот может уменьшить ожидание
CPU ценой памяти и задержки ввода. Слот хранит нативные команды, completion,
временные диапазоны, зависимости и callbacks. Статические ресурсы общие.
Число слотов не определяет число изображений swapchain.

| Зачем могут понадобиться разные пулы Vulkan | Решение |
| --- | --- |
| Один слот занят GPU, другой записывается | Разделяем пулы по слотам. Сброс целиком лишь после окончания всех работ из пула |
| Независимый upload дольше кадра | При необходимости выделяем внутренний пул с собственным completion |
| Параллельная запись | В будущем собственные пулы потоков или внешняя синхронизация |
| Разные queue families | Пулу соответствует конкретное семейство. Сейчас одна graphics queue |

Отмена одной записи не сбрасывает пул, из которого исполняются другие.
Сбор завершившихся работ продолжается и без активного окна. Обычный кадр
не вызывает `vkDeviceWaitIdle`, `vkQueueWaitIdle` или `glFinish`.

### Completion callbacks

```cpp
const bool registered = cmd->OnComplete([readback](CompletionStatus status) {
    if (status != CompletionStatus::Success) return;
    ConsumeReadback(*readback);
});
if (!registered) return;
```

- Можно зарегистрировать несколько обработчиков. Каждый принятый обработчик
  получает ровно один терминальный статус на render thread.
- `Success` выдаётся после GPU completion, `Cancelled` при отмене записи,
  `DeviceLost` при потере устройства, `Error` при прочей ошибке. Это не
  подтверждение показа кадра на дисплее.
- Ресурсы живут до возврата последнего обработчика. Исключение в одном
  перехватывается и логируется, остальные получают результат. Долгую обработку
  копии данных отправляем на worker. Не сохраняем ссылки на стек вызывающего кода.
- До передачи работы драйверу резервируем всё необходимое для отслеживания
  и выдачи результата. Не допускаем потери ссылок из-за OOM после принятия работы.
  Сбор и вызов обработчиков разделяем, чтобы повторный вход не разрушил обход.
- `bool OnComplete(CompletionCallback) noexcept` возвращает `false`, если
  зарегистрировать обработчик не удалось. В этом случае он не будет вызван.

<a id="barriers"></a>
## 6. Барьеры и откат состояния

Зависимости ссылок отвечают за время жизни. Барьеры отвечают за порядок доступа
и видимость данных. Удержание изображения не делает предыдущую запись видимой.

Берём из Rakurs подготовку стандартных масок, переходы без смены layout
и группировку. Разрешаем уточнить stage/access явно. Не фиксируем все
offscreen images в General и не заменяем каждую зависимость полной
синхронизацией всех стадий.

```cpp
struct ImageState {
    ImageLayout layout;
    PipelineStage stages;
    Access access;
};
struct BufferState {
    PipelineStage stages;
    Access access;
};
struct ImageBarrier {
    Image* image;
    ImageState before, after;
    ImageSubresourceRange range = {};
};
struct BufferBarrier {
    Buffer* buffer;
    BufferState before, after;
    uint64_t offset = 0, size = WholeSize;
};
```

| Минимальный layout | Обычная область применения |
| --- | --- |
| `Undefined` | Первый доступ с отбросом содержимого. Сам по себе не упорядочивает предыдущую работу |
| `General` | Storage read/write, при необходимости консервативная зависимость |
| `ColorAttachment` | Color output, чтение и запись attachment |
| `DepthAttachment` | Ранние и поздние depth/stencil tests, чтение и запись |
| `DepthReadOnly` | Depth tests без записи, при sampling учитываем и shader stages |
| `ShaderReadOnly` | Shader read в допустимых стадиях. Для узкой зависимости есть `FragmentSampled` |
| `TransferSrc`, `TransferDst` | Копирование, чтение или запись |
| `Present` | Управляется swapchain backend |

Stage flags покрывают vertex input, vertex/fragment/compute shaders, color output,
depth/stencil tests, transfer, host, none и all commands. Access flags различают
vertex/index/uniform reads, shader, color, depth, transfer и host reads/writes.
Готовые состояния добавляем по реальным сценариям. Можно задать точную пару
для shader write → shader read при неизменном General. Равенство layouts
не служит причиной отбросить зависимость.

```cpp
cmd->Transition(*image, ImageLayout::TransferDst);
cmd->UploadImage(*image, pixels, region);
cmd->Transition(*image, ImageStates::FragmentSampled);

ImageBarrier barriers[] = {
    {normal.Get(), ImageStates::ColorAttachment, ImageStates::FragmentSampled},
    {depth.Get(), ImageStates::DepthAttachment, ImageStates::DepthReadOnly}
};
cmd->SetBarriers(barriers, {});
```

`SetImageBarrier` и `SetBufferBarrier` сводятся к `SetBarriers`. Заимствованные
указатели добавляются в зависимости команды. Vulkan использует
`vkCmdPipelineBarrier`. В GLES layout логический. Для неявно упорядоченных GL
операций команда может не потребовать вызова, а для shader writes при поддержке
GLES 3.1+ backend выбирает биты `glMemoryBarrier` по следующему потребителю.

### StateRollback

Пример для изображения, которое уже читалось в fragment shader.

| Событие | Текущее состояние Image | Снимок |
| --- | --- | --- |
| До Begin | FragmentSampled | Пусто |
| Transition в TransferDst | TransferDst | FragmentSampled |
| Transition в General для compute write | General, ComputeShader, ShaderWrite | Тот же FragmentSampled |
| Если запись отменена | FragmentSampled | Пусто |
| Если вместо отмены Submit принят | General, ComputeShader, ShaderWrite | Пусто |

В первой версии автоматическое состояние относится к целому Image. Сохраняем
один снимок на изменённое изображение, даже если в записи десять переходов.
Снимок содержит указатель и исходный **полный** ImageState. За lifetime указателя
отвечает ResourceDependencies. При 64-битном указателе и трёх 32-битных полях
типичная запись занимает 24 байта. Для 32 изображений это около 768 байт без
резерва контейнера. Это оценка ABI, не гарантия размера.

1. При первом изменении удержать Image, получить право менять его состояние
   и сохранить снимок до мутации. При ошибке выделения пометить запись Invalid.
2. Подготовить и записать барьер. Следующий Transition видит уже изменённое
   состояние. Оно описывает порядок команд, а не физически завершённую работу.
3. Несколько записей на render thread могут читать одну Image в уже установленном
   layout. В каждой записи читатель учитывается один раз. Совместимы sampled,
   источник копирования и read-only depth с Load и Store. Запись, storage image
   и любой барьер, включая переход без смены layout, требуют эксклюзивного доступа
   ко всей Image. Единственный читатель может стать писателем. При наличии
   других читателей конфликтующая запись переходит в Invalid.
4. Успешная отправка фиксирует состояние и очищает снимки. Дальнейшая запись
   в той же очереди может опираться на него до сигнала fence с нужными barriers.
5. При отмене или отказе до исполнения восстановить снимки **до** снятия
   зависимостей. При частично исполненном GLES-потоке откат CPU-снимка
   не отменит GL-вызовы. Удержать ресурсы до безопасного завершения, сообщить
   ошибку и считать затронутое состояние недостоверным до восстановления.

`Transition` возвращает void. Успех записи не равен успешному Submit. Отдельный
метод чтения ожидаемого layout допустим. Начинаем с компактного списка,
индексацию по recording ID вводим только после измерений.

Явный диапазон обязателен при независимой обработке mip/layer. Пока нет
полного учёта поддиапазонов, не выдаём состояние одного mip за состояние
всего Image. Для генерации mipmaps backend проводит серию внутренних переходов,
завершая её единым состоянием. Для произвольных расходящихся состояний
предстоит выбрать представление или ограничить автоматические переходы.

<a id="transfers"></a>
## 7. Обмен данными с GPU

| Операции | Ответственность |
| --- | --- |
| `Buffer::Map / Unmap / Flush / Invalidate / Write` | Проверка доступа, offset, размера, выравнивания и когерентности. Указатель действует только в период mapping |
| `CopyBuffer / CopyBufferToImage / CopyImageToBuffer / CopyImage / BlitImage` | Явные usage, регионы, границы, mip, слой, aspect и допустимые форматы |
| `UploadBuffer / UploadImage` | Backend резервирует staging и копирует входные CPU-данные до возврата. Переходы остаются явными |
| `GenerateMipmaps` | Нативная генерация или цепочка blit для совместимых форматов. Сжатые текстуры можно поставлять с готовыми уровнями |
| Readback | Копирование в GpuToCpu buffer, затем OnComplete. Нет отдельного публичного ticket |

Режимы `Auto` и `CpuToGpu` допускают запись через Map или Write,
`GpuToCpu` открывает диапазон для чтения, `GpuOnly` принимает начальные данные
при создании. В Vulkan начальные данные при создании требуют доступного CPU
размещения. Для отдельной загрузки используем UploadBuffer и TransferDst.
У буфера может быть один активный mapping. Map и Write отклоняются, если
незавершённые команды уже используют буфер, в том числе через descriptor set.
Смещения Flush и Invalidate отсчитываются от начала буфера. Вызов без аргументов
охватывает весь отображённый диапазон. Map для чтения выполняет Invalidate,
Unmap для записи сбрасывает изменения во всём диапазоне.

Частые обновления получают разные диапазоны кольцевого буфера или слоты кадра.
Не перезаписываем память, пока её читает GPU. Учитываем alignment нативных
non-coherent ranges. Staging переиспользуется после завершения потребителей.
Отмена до Submit возвращает неиспользованные диапазоны. Для крупных загрузок
делим операции на части, без ожидания всей очереди на каждую текстуру.

Для readback задаём формат, область, row pitch и порядок строк. До mapping
обеспечиваем зависимость transfer write → host read. После успешного completion
отображаем нужный диапазон, при необходимости выполняем Invalidate на отображённой
памяти, копируем с учётом шага строк и снимаем mapping. При отмене или loss
данных для чтения нет. Снимок для worker должен владеть своей CPU-копией.

<a id="shaders"></a>
## 8. Шейдеры, layouts и descriptors

```text
shaders/common/*.glsl + forward, gbuffer, postprocess, compute
            ↓ glslc (GLSL 450, Vulkan semantics)
          SPIR-V → spirv-val
            ├── Vulkan shader code
            ├── SPIRV-Cross reflection → metadata
            └── SPIRV-Cross → GLSL ES 300 / 310
                           ↓
       ShaderAsset в build/generated/shaders/
```

Инструменты работают на машине сборки, в том числе при Android cross-compile.
CMake отслеживает includes, профили и параметры генерации. Для начала встраиваем
код и metadata через generated headers. Возможные промежуточные файлы —
`forward.vert.spv`, `forward.vert.gles`, `forward.vert.json` и `forward.vert.hpp`.
На телефоне GLES-драйвер компилирует сгенерированный GLSL ES и линкует программы.
SPIRV-Cross, glslc и JSON reflection во время кадра не нужны.

| Профиль | Ограничения |
| --- | --- |
| Portable | Общий graphics-путь GLES 3.0 и Vulkan, UBO, sampled images и MRT в пределах лимитов |
| Compute | GLSL ES 3.10 и Vulkan при нужных compute/storage возможностях |
| VulkanOnly | Явно помеченный вариант для расширенных возможностей. Для общей функции у renderer есть совместимый путь |

Не всякий GLSL 450 переводится в GLES. Сборка проверяет целевой профиль,
совместимость интерфейсов, раскладку и трансляцию. Проверяем vertex inputs,
межстадийные locations, fragment outputs, set/binding, типы и размеры массивов,
видимость по стадиям, размеры и смещения полей UBO и push constants.
Метаданные учитывают реальные имена после трансляции. Несовместимость сообщает
файл, стадию, binding и ожидаемый/фактический тип.

### Явные layouts

```cpp
auto frameLayout = device->CreateDescriptorSetLayout({
    .bindings = {{0, DescriptorType::UniformBuffer, ShaderStage::All}}
});
auto materialLayout = device->CreateDescriptorSetLayout({
    .bindings = {
        {0, DescriptorType::UniformBuffer, ShaderStage::Fragment},
        {1, DescriptorType::CombinedImageSampler, ShaderStage::Fragment}
    }
});
auto layout = device->CreatePipelineLayout({
    .sets = {frameLayout, materialLayout, passLayout},
    .pushConstantSize = 128
});
auto vs = device->CreateShader({.asset = shaders::ForwardVert, .layout = layout});
auto fs = device->CreateShader({.asset = shaders::ForwardFrag, .layout = layout});
auto material = device->CreateDescriptorSet(materialLayout);
material->WriteBuffer(0, materialBuffer);
material->WriteImage(1, albedo->GetView(), sampler);
```

- DescriptorSetLayout описывает bindings одного set. PipelineLayout объединяет их
  в порядке set index и объявляет push constant range. Shader создаётся с известным
  layout. Vulkan передаёт set layouts и ranges в `vkCreatePipelineLayout`.
- Reflection проверяет явно заданный контракт. Общий layout может содержать
  bindings, не используемые конкретной стадией. Один layout переиспользуется
  совместимыми шейдерами. У forward, shadow, postprocess и compute они могут различаться.
- DescriptorSet удерживает конкретные buffers, views и samplers. Поддерживаем
  UniformBuffer, CombinedImageSampler, StorageBuffer и StorageImage по capabilities.
  Нативные descriptor pools внутренние. Записанная команда должна видеть свою
  версию ресурсов даже после изменения материала. Bind фиксирует версию.
  Запись нового значения при наличии читателей отделяет новую версию от старой.
  Vulkan создаёт набор лениво, повторный bind без изменений использует его снова.
  У каждого DescriptorSetLayout свои пулы от восьми наборов с ростом и списком
  свободных наборов. Возврат возможен после последнего пользователя версии,
  включая GPU. TrimMemory удаляет полностью свободные пулы.
- Типовая конвенция renderer — set 0 для камеры, света и кадра, set 1 для материала,
  set 2 для ресурсов прохода. RHI не привязывает номера к этой семантике.
- В GLES стадии одного PipelineLayout получают единую таблицу SSBO и storage
  images. Каждому типу отведено своё пространство индексов. В порядке sets
  и объявлений резервируются все элементы массивов, включая привязки, которые
  конкретная стадия не использует. При создании Shader проверяются лимиты слотов
  и подставляются индексы в сгенерированные определения GLSL ES.
- BindDescriptorSet в GLES запоминает требуемые наборы. Перед Draw, DrawIndexed
  и Dispatch применяются изменённые привязки. UploadImage, CopyBufferToImage
  и GenerateMipmaps помечают наборы с текстурами для повторной установки.
  После смены шейдеров наборы требуется привязать заново.

### Push constants

Переносимый предел **128 байт**. Например, transform и четыре uint занимают
80 байт при следующей раскладке.

```glsl
layout(push_constant, std140) uniform Object {
    mat4 model;
    uint objectId;
    uint materialId;
    uint flags;
    uint padding;
} object;
```

Vulkan использует `vkCmdPushConstants`. Для GLES генерируем UBO
(`--glsl-emit-push-constant-as-ubo`) и выдаём выровненный диапазон внутреннего
кольцевого буфера. Байты копируются при записи. Не полагаемся на совпадение
padding C++/GLM и shader layouts без проверки offsets.

```cpp
cmd->BindShaders({vs, fs});
cmd->BindDescriptorSet(0, frameSet);
cmd->BindDescriptorSet(2, passSet);
for (const auto& item : draws) {
    cmd->BindDescriptorSet(1, item.material);
    cmd->SetPushConstants(item.constants);
    cmd->BindVertexBuffer(0, item.vertices);
    cmd->BindIndexBuffer(item.indices, IndexType::UInt32);
    cmd->DrawIndexed(item.indexCount);
}
```

Compute использует тот же принцип — `BindShaders({cs})`, совместимые наборы,
опциональные константы и `Dispatch(x, y, z)` за пределами rendering scope.

<a id="rendering"></a>
## 9. Проходы и динамическое состояние

**Одна плоская структура, один SetRenderingState.** Renderer передаёт полное
состояние. Предыдущую версию и сравнение полей хранит CommandBuffer. Отдельных
SetDepthTest, SetBlendState, SetCullMode и вложенных групп состояния нет.
Viewport, scissor, vertex input, привязки и шейдеры задаются отдельно.

```cpp
struct RenderingState {
    CullMode cullMode = CullMode::Back;
    FrontFace frontFace = FrontFace::CounterClockwise;
    PolygonMode polygonMode = PolygonMode::Fill;
    float lineWidth = 1.0f;
    bool depthBias = false;
    float depthBiasConstant = 0.0f;
    float depthBiasSlope = 0.0f;
    PrimitiveTopology topology = PrimitiveTopology::TriangleList;

    bool depthTest = false;
    bool depthWrite = false;
    CompareOp depthCompare = CompareOp::GreaterOrEqual;

    bool stencilTest = false;
    StencilOp stencilFail = StencilOp::Keep;
    StencilOp stencilPass = StencilOp::Keep;
    StencilOp stencilDepthFail = StencilOp::Keep;
    CompareOp stencilCompare = CompareOp::Always;
    uint32_t stencilReadMask = 0xff;
    uint32_t stencilWriteMask = 0xff;
    uint32_t stencilReference = 0;

    bool blend = false;
    BlendFactor srcColor = BlendFactor::One;
    BlendFactor dstColor = BlendFactor::Zero;
    BlendOp colorOp = BlendOp::Add;
    BlendFactor srcAlpha = BlendFactor::One;
    BlendFactor dstAlpha = BlendFactor::Zero;
    BlendOp alphaOp = BlendOp::Add;
    ColorWriteMask colorWriteMask = ColorWriteMask::RGBA;

    bool alphaToCoverage = false;
    uint32_t sampleMask = 0xffffffff;
    bool operator==(const RenderingState&) const = default;
};
```

При применении состояния выставляем динамические параметры текущего пути.
Поля ключа сравниваем по значениям, без padding. Учитываем изменения
числа color outputs и samples между проходами. В GLES кеш должен учитывать
фактическое состояние контекста после предыдущего потока и внутренних операций
clear, blit и resolve. При потере достоверности кеша повторяем полную установку.

Базовые topology — points, lines и triangles со strips, triangle fan при поддержке.
Non-solid fill и wide lines проверяются отдельно. Переносимый wireframe возможен
через рёбра или barycentric shader. Маска записи использует биты RGBA.
Базовый blending общий для attachments. Целочисленный Object ID выводим без
blending. Независимые параметры MRT пока не поддерживаются. Базовый stencil
общий для обеих сторон, отдельные front/back параметры можно добавить в плоский
контракт по мере необходимости.

### BeginRendering и EndRendering

```cpp
enum class LoadOp { Load, Clear, Discard };
enum class StoreOp { Store, Discard };

struct ColorAttachment {
    Ref<ImageView> view;
    Ref<ImageView> resolveView;
    LoadOp loadOp = LoadOp::Clear;
    StoreOp storeOp = StoreOp::Store;
    ClearColor clearColor;
};
struct DepthAttachment {
    Ref<ImageView> view;
    LoadOp loadOp = LoadOp::Clear;
    StoreOp storeOp = StoreOp::Store;
    float clearDepth = 0.0f;
    bool readOnly = false;
};
struct StencilAttachment {
    Ref<ImageView> view;
    LoadOp loadOp = LoadOp::Clear;
    StoreOp storeOp = StoreOp::Store;
    uint32_t clearStencil = 0;
};
struct RenderingInfo {
    std::span<const ColorAttachment> colors;
    std::optional<DepthAttachment> depth;
    std::optional<StencilAttachment> stencil;
    Rect2D renderArea;
};
```

- Публичные RenderPass, RenderTarget и Framebuffer не нужны. Pass остаётся
  понятием renderer. GLES управляет FBO, Vulkan использует VkRenderPass и VkFramebuffer.
- BeginRendering копирует нужные параметры и удерживает views. Допустим проход
  только с depth. Проверяем usage, aspect, границы renderArea, совместимость
  attachment views, форматов вывода и samples. ClearColor типизирован по формату.
- При **каждом** BeginRendering viewport и scissor автоматически равны renderArea.
  `SetViewport` и `SetScissor` переопределяют их до следующего прохода.
- Load сохраняет содержимое, Clear инициализирует, Discard допускает потерю
  предыдущих данных. Store требуется последующему читателю. Read-only depth
  загружаем без очистки и без depth writes. Depth и stencil могут относиться
  к одному совместимому view, их load/store задаются раздельно.
- Число samples берём из растеризуемых attachments. Цветовой resolve выполняется
  в конце прохода в совместимый single-sample view. Если нужен только результат
  resolve, исходному MSAA view можно задать StoreOp::Discard. Depth, нормали
  и integer ID требуют разных стратегий. Не усредняем идентификаторы.

<a id="frame"></a>
## 10. Forward, G-buffer и Reverse-Z

Освещение выполняет forward pass. Отдельный G-buffer для геометрических данных
принадлежит SceneRenderer. Конкретный состав выбирают эффекты и инспектор.
Публичный RHI не знает этих имён.

```text
подготовка draw list и upload
  → тени при необходимости
  → G-buffer (opaque + alpha mask) → depth, normals, опциональный object ID
  → при необходимости resolve и SSAO
  → forward opaque → отсортированный transparent
  → postprocess / tone mapping → overlays
  → swapchain или offscreen Image
```

| Проход | Depth | Что важно |
| --- | --- | --- |
| G-buffer | Clear 0, GreaterOrEqual, запись включена | Сохранить depth, повторить alpha discard основной геометрии |
| Forward после prepass | Load, read-only, Equal | Только при совпадении позиций, глубины, покрытия и alpha mask. Иначе выбрать совместимый режим |
| Forward без готового depth | Clear 0, GreaterOrEqual, запись включена | Облегчённый путь при отсутствии потребителей дополнительных outputs |
| Transparent | GreaterOrEqual, без записи | Сортировка от дальних к ближним. Straight-alpha source-over |
| Полноэкранный postprocess | Обычно без depth test | Tone mapping для HDR, корректная линейная работа и один перевод в цветовое пространство вывода |

**Используем только Reverse-Z.** Near соответствует 1, far соответствует 0,
предпочтителен Depth32Float при поддержке. Мир правосторонний, +Y вверх, камера
смотрит вдоль −Z, front face CCW с учётом зеркальных transforms. Проекция и
backend согласуют Vulkan NDC depth [0, 1], GLES [−1, 1] и ось Y. При генерации
GLSL ES и выборе матрицы исключаем повторное преобразование координат. Проверяем
парами projection/unprojection, depth visualizer, SSAO, shadow comparison и picking.
Для straight alpha RGB использует SrcAlpha и OneMinusSrcAlpha, alpha — One
и OneMinusSrcAlpha. Обе операции Add.

```cpp
ColorAttachment hdr{.view = hdrColor->GetView()};
cmd->BeginRendering({
    .colors = std::span{&hdr, 1},
    .depth = DepthAttachment{
        .view = depth->GetView(), .loadOp = LoadOp::Load, .readOnly = true
    },
    .renderArea = area
});
RenderingState state;
state.depthTest = true;
state.depthCompare = CompareOp::Equal;
cmd->SetRenderingState(state);
DrawOpaque(*cmd);
state.depthCompare = CompareOp::GreaterOrEqual;
state.blend = true;
state.srcColor = BlendFactor::SrcAlpha;
state.dstColor = BlendFactor::OneMinusSrcAlpha;
state.dstAlpha = BlendFactor::OneMinusSrcAlpha;
cmd->SetRenderingState(state);
DrawTransparentBackToFront(*cmd);
cmd->EndRendering();
```

Здесь переходы и привязки вынесены в подготовку прохода и Draw-функции.
Прозрачную геометрию можно рисовать в той же области rendering. Для точной
привязки аннотаций к исходному треугольнику сохраняем CPU ray casting по BVH.
Object ID помогает выделению и диагностике.

**Бюджет.** При 1920×1080 без MSAA Depth32F, RG16F и R32Uint требуют примерно
по 7,9 МиБ, RGBA16F ещё 15,8 МиБ. Всего около 39,6 МиБ на набор без служебных
расходов, около 119 МиБ при тройном дублировании. Используем только нужные
outputs, регулируем render scale, сохраняем рабочий LDR-путь и проверяем,
нужно ли дублировать каждую цель. Разрешение рендера независимо от размера окна.

<a id="presentation"></a>
## 11. Android и Swapchain

```text
Compose → AndroidView → SurfaceView → SurfaceHolder → Surface
    UI thread                       │ JNI
                                    ↓
                         ANativeWindow (ссылка)
                           ├── Vulkan WSI
                           └── EGL window surface
                                    ↓
                  Android BufferQueue → SurfaceFlinger → display
```

Приложение рисует в отдельный слой. Один SurfaceView подходит обоим backend.
UI управляет жестами, панелями и жизненным циклом. Поток рендеринга владеет
устройством и выполняет GPU-вызовы. Один ANativeWindow одновременно используется
только одним из backend. Ссылке от `ANativeWindow_fromSurface` соответствует
`ANativeWindow_release` после прекращения доступа.

### Два времени жизни

Создаём отдельный Swapchain для конкретного окна. При resize того же окна
обновляем внутреннее поколение. При уничтожении Surface уничтожаем **весь**
Swapchain, сохраняя Device, статические buffers, изображения и shaders, пока
живы процесс и устройство. У нового окна новый объект Swapchain. Публичного
постоянного объекта с Attach/Detach нет. Framebuffers, depth, G-buffer и HDR
renderer создаёт по потребности независимо от presentation.

| Событие | Действие |
| --- | --- |
| `surfaceCreated` | Получить владеющую ссылку на окно и передать render thread событие с идентификатором поколения. Создать Swapchain при допустимом размере |
| `surfaceChanged` | Обновить размер в пикселях. Ноль приостанавливает Acquire. Для того же окна Resize, обновление aspect и зависимых targets |
| `onPause / onResume` | Меняется активность приложения. Проверить также готовность окна и Device. Surface может пережить паузу |
| `surfaceDestroyed` | Запретить новые кадры старого окна. Завершить или отменить acquisition, урегулировать presentation, уничтожить Swapchain, отпустить окно, подтвердить UI прекращение доступа **до возврата из callback** |
| `SurfaceLost` | Прекратить использование старой цели. Дождаться действительного окна и создать новый Swapchain |
| `DeviceLost` | Остановить новые submissions, завершить callbacks, восстановить Device и ресурсы из CPU/cache согласно политике renderer |

События от старого окна не применяются к новому. Acquire имеет ограниченное
ожидание, render thread обрабатывает detach даже при паузе. Он не ждёт ответа
UI, пока UI ждёт подтверждения detach. Удержание ссылки на окно не заменяет
этот протокол. При завершении процесса рассчитываем на восстановление assets.

### Публичный контракт

```cpp
struct SwapchainDesc {
    NativeWindowHandle window;
    Extent2D extent;
    Format format = Format::RGBA8Unorm;
    PresentMode presentMode = PresentMode::Fifo;
    uint32_t imageCount = 3;
};

class Swapchain {
public:
    virtual ~Swapchain() = default;
    virtual Extent2D GetExtent() const noexcept = 0;
    virtual Format GetFormat() const noexcept = 0;
    virtual PresentMode GetPresentMode() const noexcept = 0;
    virtual uint32_t GetImageCount() const noexcept = 0;
    virtual SwapchainStatus Acquire(SwapchainFrame&) noexcept = 0;
    virtual SwapchainStatus Present(SwapchainFrame&&) noexcept = 0;
    virtual void Discard(SwapchainFrame&&) noexcept = 0;
    virtual SwapchainStatus Resize(Extent2D) noexcept = 0;
};
```

NativeWindowHandle изолирует платформенные заголовки. Для первой версии нужен
только Android. Предпочтения по extent, формату, цветовому пространству, transform,
режиму и числу images сверяем с поверхностью. FIFO — базовый режим. Mailbox
и Immediate допустимы при поддержке. Getters сообщают фактические параметры.
Если EGL скрывает число внутренних буферов, `GetImageCount()` возвращает 0.

`SwapchainFrame` перемещаемый, с доступом к `GetColorView()` и `GetExtent()`.
Кадр удерживает уникальный view и номер захвата. На render thread деструктор
и перемещение поверх занятого кадра автоматически вызывают Discard для живого
захвата. Это может потребовать ожидания GPU. Перемещённый кадр пуст. При
отсоединении Swapchain ссылка из view на окно сбрасывается, поэтому кадр
можно безопасно уничтожить и после Swapchain.
В начальной версии одно активное окно и один ещё не переданный на показ
acquisition. Заимствованный доступ к target действует только для этого кадра.
Сохранённый Ref не продлевает право использования устаревшего изображения.

```cpp
SwapchainFrame frame;
const auto a = swapchain->Acquire(frame);
if (a != SwapchainStatus::Success && a != SwapchainStatus::Suboptimal) {
    HandleSurfaceStatus(a);
    return;
}
auto cmd = device->CreateCommandBuffer();
if (!cmd) return; // автоматический Discard
cmd->Begin();
RecordSceneAndOutput(*cmd, frame.GetColorView(), frame.GetExtent());
cmd->End();
auto s = device->Submit(std::move(cmd), frame);
if (s != SubmitStatus::Success) {
    swapchain->Discard(std::move(frame));
    HandleSubmitFailure(s);
    return;
}
auto p = swapchain->Present(std::move(frame));
HandlePresentResult(p, a == SwapchainStatus::Suboptimal);
```

- Submit получает frame **до** отправки на GPU для установки acquire wait.
  Проверяем Device, поколение, соответствие записанной цели и одноразовость.
  Backend сам делает входной и выходной layout transitions для swapchain.
- Каждый полученный кадр завершается ровно одним Present либо Discard.
  После неудачной отправки Discard учитывает уже начатую работу и loss.
- Suboptimal при Acquire даёт валидный кадр, перестройку можно запланировать.
  OutOfDate требует пересоздания. SurfaceLost, DeviceLost и Error различаются.
  При паузе или истечении timeout возвращаем `Unavailable` без frame.
- В GLES `Acquire` подготавливает EGLSurface и логический view default framebuffer.
  `Present` вызывает `eglSwapBuffers`. Перед удалением window surface переносим
  EGLContext на совместимый pbuffer 1×1. EGLConfig должен допускать оба типа
  поверхности. Потеря EGLContext требует восстановления ресурсов.

### Vulkan WSI и поколения

```text
VulkanSwapchain → VkSurfaceKHR
  ├── active generation  → VkSwapchainKHR, external images, views, present sync
  └── retired generations → до безопасного освобождения
```

Слот кадра и image index независимы. Например, CPU использует слоты 0, 1, 0, 1,
а Acquire возвращает изображения 2, 0, 1, 2. Слот хранит пул, fence выполнения
и acquire semaphore. Семафор, которого ждёт presentation, привязываем к
изображению либо используем доказанное завершение present. Не сбрасываем
fence слота до уверенности, что будет отправка, и обрабатываем отказ submit.

1. Для resize той же поверхности запрашиваем capabilities и создаём новое
   поколение с `oldSwapchain`. После вызова с валидным oldSwapchain прежний
   объект retired даже при ошибке создания. Новый Acquire на нём недопустим.
2. Ищем `VK_KHR_swapchain_maintenance1`, затем `VK_EXT_swapchain_maintenance1`
   с требуемыми instance extensions и включённой feature. Расширение опционально.
3. Present fences позволяют определить, когда освобождаются ресурсы показа.
   После завершения GPU-потребителей и всех относящихся к поколению present
   операций освобождаем прежние views, sync и swapchain. Это не измерение
   момента показа на дисплее. Ограничиваем накопление поколений при частом resize.
4. При Discard с maintenance освобождаем приобретённый image через
   `vkReleaseSwapchainImagesKHR/EXT`, когда GPU его больше не использует.
   Отдельно обеспечиваем потребление или безопасное выведение из обращения
   acquire semaphore. Release не сбрасывает его.
5. Без maintenance повторное приобретение того же изображения с завершённым
   acquire даёт точку переиспользования соответствующей present-синхронизации.
   При resize применяем отложенную очистку старого поколения по схеме Khronos
   с отслеживанием первого завершённого present нового поколения. Для отмены
   без release допустим консервативный вывод старого swapchain из обращения.
   Для окончательного detach без следующего present нужен отдельный проверенный
   путь завершения WSI. Обычный submit fence сам по себе недостаточен.
6. Смена совместимых present modes, scaling и deferred allocation — возможные
   оптимизации по capabilities. Они не отменяют OutOfDate и контракт Android.

<a id="debug"></a>
## 12. Диагностика и Tracy

DebugMode и callback задаются при создании Device. Во время работы режим
не меняется. Имена ресурсов и области команд можно задавать при записи.

| Режим | Поведение |
| --- | --- |
| Disabled | Критические ошибки и обязательные проверки. Отладочные метки ничего не делают |
| Debug | Плюс доступные сообщения драйвера, `SetDebugName`, Begin/EndDebugGroup, RAII DebugScope |
| Validation | Плюс расширенные проверки RHI, доступный Vulkan validation layer и проверки GLES |

Проверяем диапазоны, совместимость attachments и layouts, чужие ресурсы,
динамическое состояние и порядок команд. Не вводим полный дублирующий слой
виртуальных обёрток. Наличие debug messenger не гарантирует наличия validation
layer. LogCallback получает уровень, источник и заимствованный текст.
Для хранения строку копируют. Не допускаем исключений и повторного входа
в драйвер из обработчика. Android Logcat или файл выбирает приложение.

**Tracy** включается отдельно параметром сборки `POCKETSCENE_ENABLE_TRACY`,
по умолчанию выключен. Макросы `PS_PROFILE_FRAME`, `PS_PROFILE_SCOPE` и
`PS_PROFILE_ALLOC/FREE` исчезают при отключении. Есть CPU-зоны записи и Submit,
метки кадров Android. В Vulkan создаём Tracy context при доступных timestamps
на graphics queue. На этом этапе отдельные GPU-зоны проходов и сбор их времени
не подключены. Замеры ниже используют часы CPU.

<a id="migration"></a>
## 13. Миграция, проверки и открытые детали

### Владение после миграции

В `renderer/src/rhi/device.cpp` функция CreateDevice открывает выбранный backend
через OpenGlStorage или OpenVulkanStorage. У каждого Device одна очередь.
Storage хранит возможности устройства и состояние текущего поколения ресурсов.
Проверка принадлежности ресурса сравнивает его Storage с текущим.

| Компонент | Ответственность |
| --- | --- |
| `device.cpp` | Выбор backend, фабрики ресурсов и команды отправки |
| `backend.hpp` | Возможности устройства, логирование и сигнал потери устройства внутри RHI |
| `execution.cpp` | Запись и валидация, удержание зависимостей, очередь и callbacks |
| `storage.cpp` | Реестр ресурсов, отложенное освобождение с других потоков и кеш ImageView |
| `gles3/` | EGL, диагностика, возможности, GL-ресурсы и исполнение потока команд |
| `vulkan/` | Контекст Vulkan, диагностика, возможности, VMA, нативная запись и WSI |
| [pipeline_stage.inl](../renderer/src/rhi/vulkan/pipeline_stage.inl) | Ключи и кеши пайплайнов, библиотеки, контроль компиляции и метрики Tracy |
| [render_pass.inl](../renderer/src/rhi/vulkan/render_pass.inl) | Совместимость проходов, imageless framebuffer и динамические состояния |
| [descriptor_pool.inl](../renderer/src/rhi/vulkan/descriptor_pool.inl) | Рост пулов каждого layout и возврат наборов после последнего использования |

При закрытии Device очередь завершает отправленные команды и отменяет остальные
записи. После отвязки окна Storage освобождает нативные ресурсы и закрывает
контекст на потоке рендера. Если у приложения остались Ref, они удерживают
закрытый реестр и C++-объекты. Последний Ref можно отпустить на другом потоке
без повторного обращения к драйверу.

### Порядок реализации

1. **Core.** Для запуска добавлены `core/ref.hpp`, `core/profiling.hpp`,
   `ResourceDependencies` в `rhi/resources.hpp` и логирование в `rhi/types.hpp`.
   OnComplete допускает повторный вызов CollectCompleted из callback.
2. **Публичные интерфейсы готовы** в `renderer/include/pocketscene/rhi/`.
   Типы, descriptors, виртуальные ресурсы, Device, CommandBuffer и Swapchain.
   Тест `renderer.device.contracts` работает без драйверов.
3. **Запуск backend готов** в `renderer/src/rhi/`. Явный выбор и Auto,
   запрос возможностей, проверка обязательных функций, диагностика и Tracy.
   [Команды проверки](rhi-native-api.md#startup-tests).
4. **Ресурсы готовы.** VMA, GLES storage, статистика и кеш views. Тесты
   `renderer.storage.*` проверяют mapping, ошибки создания, 1000 буферов,
   повторный GetView, последний Ref, чужое поколение и позднее освобождение.
5. **Команды.** Vulkan записывает в нативный command buffer. GLES копирует
   команды и параметры в выровненный поток. Для каждого эксклюзивно
   используемого Image запись хранит исходный state. Для чтения без
   изменений достаточно указателя для снятия блокировки. После Submit изменения зафиксированы, при
   отмене восстановлены, при частичном исполнении GLES сброшены в Undefined.
   Очередь возвращает внутренние пулы после GPU completion. Зависимости живут
   до конца callbacks. Запись удерживает версию привязанного DescriptorSet.
6. **Шейдеры.** CMake собирает GLSL 450 в SPIR-V, GLSL ES и reflection.
   Проверены одинаковый binding 0 в двух sets, переставленные sets, нехватка
   места и полная запись 128 байт push constants. Нативный Vulkan layout общий
   для всех стадий одного PipelineLayout.
7. **Offscreen.** Тесты проверяют пиксели треугольников с Reverse-Z и alpha,
   текстурированную геометрию, MRT, генерацию mip, доступный MSAA resolve,
   readback с отступом строки и compute +1. Отдельный тест без драйвера
   имитирует OOM, ошибку отправки, частичное исполнение и потерю устройства
   при отправке или ожидании fence. Проверяется однократность callbacks.
8. **Android.** SurfaceView передаёт события через HandlerThread и JNI.
   В эмуляторе API 37 проверены Auto → GLES 3.0, смена режимов, поворот
   на паузе и возврат из фона. SwiftShader 4 использует Depth16 и вариант
   GLSL ES с обычными uniforms для совместимых блоков из vec4 и mat4.
   В Linux тесты Vulkan WSI проверяют повторный Acquire, Discard до и после
   Submit, resize, устаревший кадр и detach с захваченным изображением.
   Unavailable, OutOfDate и SurfaceLost дополнительно имитируются без драйвера.
9. **Интеграция.** Preview записывает нормали RGBA8, ID R32Uint и depth.
   Для процедурного объекта матрица поворота отделена от масштаба и смещения
   в clip space. Нормали зависят только от поворота. Блок объекта занимает 128 байт.
   Forward переиспользует depth с Equal. Цвет RGBA16F при поддержке или
   RGBA8 проходит через полноэкранный вывод. Тесты пересоздают Device и
   восстанавливают ресурсы из CPU-кеша. Режимы сцены используют 1 или 1000
   размещений общей геометрии.

### Контрольные замеры

Linux, программные драйверы Mesa 25.0.7, Debug с validation, без Tracy.
Медианы пяти запусков renderer.execution при 160×128, LDR, после прогрева.
«Запись» включает создание CommandBuffer и запись копирования. «До completion»
отсчитывается с той же точки, включает Submit и ожидание readback до Map.
Для 1 объекта используется сетка 144×18, для 1000 — 24×5. Каждый объект
вызывается отдельно в каждом из двух геометрических проходов.

| Backend | Размещений | Запись, мс | До completion, мс | MemoryStats.usedBytes |
| --- | --- | --- | --- | --- |
| Vulkan 1.3 (до перехода) | 1 | 0,552 | 3,453 | 619856 |
| Vulkan 1.3 (до перехода) | 1000 | 10,214 | 87,839 | 619856 |
| GLES 3.2 | 1 | 0,086 | 2,276 | 619172 |
| GLES 3.2 | 1000 | 5,561 | 112,785 | 619172 |

Кадры RGB для одного объекта после восстановления совпали побайтно. Счётчик
отражает буферы и изображения RHI. Он не учитывает CPU-поток команд,
служебную память драйвера и WSI. Эти замеры не характеризуют мобильный GPU.

### Текущие границы и дальнейшие проверки

- Состояние отслеживается на весь Image. Разнонаправленные переходы отдельных
  mip и слоёв отклоняются. Копирование сжатых форматов пока не поддержано.
- Верхняя граница записи — 8 sets, 8 цветовых целей и 16 vertex bindings
  с учётом ограничений устройства. Реализован resolve цвета, без resolve
  целочисленного ID, depth и stencil. Толщина линии фиксирована в 1.
- Показ использует FIFO. GLES выводит напрямую в default framebuffer.
  В Vulkan одно промежуточное изображение на поколение копируется в WSI
  при End. Нужен TransferDst на поверхности. При resize очередь дожидается
  работы GPU. Без maintenance храним до трёх старых поколений, при достижении
  лимита и окончательном detach вызываем vkQueueWaitIdle.
- Headless Lavapipe проверен с present fences и без maintenance. В Mesa 25.0.7
  возврат изображения через vkReleaseSwapchainImagesEXT на headless surface
  вызвал падение внутри драйвера. В тесте при Discard выводим поколение из
  обращения. Android вызывает соответствующую функцию KHR или EXT. Её нужно
  проверить на телефоне вместе с быстрыми сменами окна, потерей устройства,
  давлением памяти и стоимостью копирования в WSI.

### Материалы для реализации

- [Android Vulkan Profiles](https://developer.android.com/ndk/guides/graphics/android-vulkan-profile)
  и [профиль Android 2025](https://github.com/KhronosGroup/Vulkan-Profiles/blob/main/profiles/Android/VP_ANDROID_vulkan_profile_2025.json)
- [Shader Objects](https://docs.vulkan.org/samples/latest/samples/extensions/shader_object/README.html),
  [VkShaderCreateInfoEXT](https://docs.vulkan.org/refpages/latest/refpages/source/VkShaderCreateInfoEXT.html)
  и [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross)
- [Пулы и потоки](https://docs.vulkan.org/guide/latest/threading.html),
  [примеры Synchronization2](https://docs.vulkan.org/guide/latest/synchronization_examples.html)
  и [Vulkan Memory Allocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator)
- [SurfaceView](https://source.android.com/docs/core/graphics/arch-sv-glsv),
  [SurfaceHolder.Callback](https://developer.android.com/reference/android/view/SurfaceHolder.Callback)
  и [ANativeWindow](https://developer.android.com/ndk/reference/group/native-activity)
- [Пересоздание swapchain](https://docs.vulkan.org/samples/latest/samples/api/swapchain_recreation/README.html),
  [повторное использование семафоров](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html)
  и [swapchain maintenance](https://docs.vulkan.org/refpages/latest/refpages/source/VK_KHR_swapchain_maintenance1.html)

Сопоставление с нативными вызовами находится в `docs/rhi-native-api.md`.
Более широкий контекст сцены, материалов и picking — в `docs/rendering-architecture.md`.
