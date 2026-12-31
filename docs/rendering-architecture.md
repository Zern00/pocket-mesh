# Архитектура рендеринга PocketScene

**29 декабря 2026.** Целевая архитектура инспектора. Устройство, команды,
ресурсы и синхронизацию определяет [спецификация RHI](rhi.md).
[Справочник backend](rhi-native-api.md) показывает нативные операции.
[Возможности Android](rhi-extensions.md) связывают AVP 2022, форматы Preview и расширения RHI.
Состояние работающего прототипа приведено в разделе 17.

Документ описывает локальный renderer и его связь с приложением. Сетевые
контракты, сервер генерации моделей и совместное редактирование здесь
не фиксируются. Получение модели из сети для renderer не отличается
от открытия локального, уже подготовленного asset.

Обозначения:

- **Решение** — договорённость из обсуждения, на которую опирается архитектура.
- **Предлагаемый default** — конкретизация для первой реализации; её можно
  пересмотреть без смены архитектуры.
- **Позже** — предусмотренная граница расширения, но не обязательство писать
  эту функцию или создавать пустые файлы сейчас.

## 1. Назначение и принятые решения

PocketScene — мобильный инспектор моделей, а не универсальный игровой движок.
Основной сценарий: открыть объект, изучить материал и геометрию, переключить
режим отображения, поставить аннотацию, посмотреть диагностический результат.
Дополнительный сценарий: разместить, например, 1000 экземпляров этого объекта
в небольшой тестовой сцене и измерить производительность.

| Область | Решение |
| --- | --- |
| Языки | C++20 для renderer, ресурсов, математики и графических backend; Kotlin/Compose для Android UI и lifecycle |
| Математика | GLM; свои векторы, матрицы и библиотеку математики не пишем |
| Backend | Auto выбирает Vulkan 1.1 с классическими пайплайнами либо OpenGL ES 3.0 |
| Общий низкоуровневый интерфейс | `Device`, независимый `CommandBuffer` и `Swapchain` для обоих backend |
| Вывод | Один активный `RenderView`, без разделения экрана |
| Термины | `Surface` — цель вывода; `Viewport` — прямоугольник рисования; `Scissor` — прямоугольник отсечения |
| Сцена | Одна модель и размещения в RenderView, без публичного World |
| Владение | Типизированные RAII-ссылки, intrusive Ref для GPU-ресурсов |
| Потоки | Изменение состояния renderer и GPU-вызовы — на render thread; подготовка данных — на workers |
| Геометрия | В первой версии статическая; transforms, параметры материалов и освещения могут меняться |
| Освещение | Один `DirectionalLight`; граница для `Environment` и непрямого освещения |
| Материалы | Базовая metallic-roughness PBR-модель; `Opaque`, `Mask` и `Blend` |
| HDR | Внутренний HDR при поддержке нужных возможностей; рабочий LDR fallback обязателен |
| Дисплей | Пока SDR; HDR-вывод на экран Android — отдельная будущая задача |
| Шейдеры | GLSL 450 → SPIR-V, GLSL ES и reflection при сборке |
| Выбор поверхности | Асинхронный picking; первоначально CPU ray casting с BVH |
| GPU-проходы | Forward с отдельным G-buffer для глубины, нормалей и дополнительных outputs |

В этом документе «первая версия» означает первый полноценный локальный
инспектор. Первый шаг переписывания backend значительно меньше: общие
проверка общих интерфейсов и первого рабочего прохода. Этапы разделены в разделе 18.

## 2. Что берём из Godot и что не копируем

Берём разделение на высокоуровневый `RenderingServer`, хранилища ресурсов,
построение проходов renderer и низкоуровневый графический backend. Также
заимствуем идею непрозрачных идентификаторов, отделение логической сцены
от GPU-объектов и хранение встроенных шейдеров отдельными исходниками.

Важное отличие: в Godot OpenGL не использует `RenderingDevice`. У нас GLES
тоже реализует общий интерфейс устройства — это собственное решение проекта,
а не точное воспроизведение Godot. Оно уменьшает дублирование логики
инспектора, но требует аккуратно ограничить общий API.
[Источник: архитектура рендеринга Godot](https://docs.godotengine.org/en/stable/engine_details/architecture/internal_rendering_architecture.html).

Не переносим `Node`/`SceneTree`, объектную reflection Godot, редактор сцен, физику, ECS,
собственный shader language, Forward+, GI-системы и универсальный render graph.
Не делаем Vulkan-подобные сущности обязательными, если GLES не может честно
выполнить их контракт.

## 3. Слои и направление зависимостей

```text
Android UI / Compose / lifecycle / gestures
                    |
             Kotlin → JNI adapter
                    |
        ObjectViewer / ModelAsset / annotations
                    |
           RenderingServer — public API
                    |
     ресурсы модели и активный RenderView
                    |
    SceneRenderer / passes / outputs / picking
                    |
        Device / CommandBuffer / Swapchain
                    |
             GLES3 или Vulkan

Android Surface → ANativeWindow → EGL или Vulkan WSI
```

Зависимость направлена вниз. Backend не знает об аннотациях, HTTP, Compose,
glTF-сцене или экранах приложения. `RenderingServer` не получает `MotionEvent`,
`GLuint`, `VkDevice`, `EGLSurface` или JNI-объекты.

### 3.1. Kotlin и C++

| Kotlin / Android | C++ |
| --- | --- |
| Экраны, панели, режимы интерфейса, списки объектов | `RenderingServer`, renderer и GPU backend |
| Android lifecycle, `Surface` callbacks, разрешения, document picker | Подготовка mesh/texture, загрузка GPU-данных, cache descriptors |
| Распознавание tap, drag, pinch и конфликтов жестов с меню | GLM, камера, построение луча, BVH, picking |
| Текст аннотаций, их редактирование и сохранение | Проекция anchor в изображение, 3D debug overlays |
| Отображение статусов, ошибок, статистики | Очередь обновлений, render thread, GPU lifetime и восстановление |

Вызовы GLES пишем на C++ рядом с остальными backend. Kotlin не дублирует
рендерер через `android.opengl.GLES30`. JNI — тонкий адаптер команд и данных,
не место для проходов, материалов или управления GPU-памятью.

Владеющие resource refs остаются в native viewer/runtime. Если Kotlin API
выдаёт wrapper на native ресурс, его удержание/`close` должно соответствовать
явной native-ссылке; число `Long` с RID само по себе RAII не обеспечивает.
Освобождение runtime не полагается только на Android GC/finalizer.

`ObjectViewer` — прикладной C++-слой над renderer: он связывает загруженную
модель с ресурсами, камерой и UI. Сетевое получение файла остаётся снаружи.
Логику распознавания жестов держим в Kotlin, математические операции orbit/pan
можно выполнять в C++-контроллере. Для тысячи transforms передаём один пакет,
а не делаем тысячу JNI-вызовов.

## 4. Сущности и терминология

### 4.1. Прикладной объект и размещения

| Сущность | Ответственность |
| --- | --- |
| `ModelAsset` | Подготовленная модель: части, имена, материалы, bounds, версия исходника, соответствие исходным primitives/triangles |
| `ModelInstance` | Прикладной экземпляр всей модели; может соответствовать нескольким `MeshInstance` |
| Содержимое RenderView | Размещения, batches, свет и окружение |
| `MeshInstance` | Ссылка на один mesh, материалы его частей, transform, visibility и layer/filter flags |
| `MeshInstanceBatch` | Множество transforms одной совместимой геометрии и материалов; элементы имеют устойчивые в пределах lifetime идентификаторы |
| `Camera` | Transform, проекция и параметры clipping; не обрабатывает Android-жесты |
| `DirectionalLight` | Направление, цвет и интенсивность одного направленного источника |
| `Environment` | Фон, ambient-настройки и данные непрямого освещения; фон и освещение могут настраиваться независимо |

`MeshInstance` — экземпляр геометрии в RenderView, не аналог `VkInstance`.
Объект API Vulkan принадлежит `VulkanContext` внутри backend.

Модель с несколькими mesh/material primitives обычно требует нескольких
`MeshInstance`. Поэтому «1000 экземпляров модели» не обязательно означает
«один instanced draw». `ModelInstance` собирает эти детали для приложения;
сам renderer не обязан знать формат glTF.

### 4.2. Вывод изображения

| Сущность | Ответственность |
| --- | --- |
| `Surface` | Логическая цель вывода: onscreen или offscreen, размер, состояние доступности и presentation binding |
| `RenderView` | Содержимое, Camera, Surface и настройки изображения/диагностики |
| `Viewport` | Прямоугольник преобразования NDC в пиксели внутри прохода |
| `Scissor` | Прямоугольник ограничения rasterization, состояние draw commands |
| `RenderOutput` | Доступный для инспекции результат прохода: color, depth или другой объявленный output |

Логический `Surface` не равен `android.view.Surface`, `EGLSurface`,
`VkSurfaceKHR`, swapchain image или FBO. Backend связывает его с платформой
либо с offscreen attachments.

Сейчас один активный `RenderView` занимает весь `Surface`. Прямоугольники
viewport/scissor всё равно нужны для GPU-команд, отдельных проходов и resize,
но не превращаются в самостоятельные публичные ресурсы с RID.
Несколько views на одном surface — возможное расширение, не текущая задача.

### 4.3. Ресурсы и внутренние GPU-сущности

| Сущность | Ответственность |
| --- | --- |
| `Mesh` | Неизменяемая геометрия, vertex layout, индексы, части, bounds и device buffers |
| `Texture` | Размер, формат, mip levels, назначение/цветовое пространство и device image |
| `Sampler` | Filtering, wrap, mip и другие параметры выборки, отдельно от изображения |
| `Shader` | Вариант программы для backend и описание её входов, bindings и outputs |
| `Material` | Shader, параметры, texture/sampler bindings, alpha и raster-параметры |
| `Buffer` | Device-память для geometry, uniforms, instance data, staging/readback |
| `Image` и `ImageView` | Хранилище изображения и ленивое представление диапазона |
| `DescriptorSet` | Набор ресурсов по явному DescriptorSetLayout |
| `PipelineLayout` | Интерфейс наборов и push constants |
| `RenderingState` | Плоское динамическое состояние, передаётся целиком |
| `RenderingInfo` | Attachments, load/store, resolve и renderArea прохода |
| `CommandBuffer` | Одноразовая запись draw, dispatch, barriers, upload и copy |
| `Swapchain` | Приобретение и показ кадра конкретного окна |

Приложение использует логические ресурсы через фасад renderer. Проходами,
целями и привязками управляет SceneRenderer. `BeginRendering` выставляет
viewport и scissor по renderArea. Их можно переопределить в пределах прохода.

## 5. RenderingServer и конфигурация RenderView

`RenderingServer` — фасад ресурсов и асинхронных операций. Он не загружает
модель по HTTP и не выбирает экран приложения.

Прикладной поток выглядит так:

```text
asset id → локальный asset/cache → ModelAsset
                           |
          создать/получить Mesh, Texture, Material
                           |
              размещения и batches
                           |
          Camera + Surface + RenderViewConfig
                           |
                      RenderView
```

Передача `object id + config` происходит в `ObjectViewer`. К моменту работы
renderer этот id разрешён в resource references; renderer не обращается
в сеть на каждом кадре и не интерпретирует id серверной модели.

### 5.1. Группы операций API

- Создание и удержание mesh/texture/shader/material.
- Создание instances/batch, Camera, Surface и RenderView.
- Применение пакетных обновлений transforms, visibility, света, камеры,
  параметров материалов и view settings.
- Запрос capabilities, доступных outputs и статистики.
- Асинхронные picking, readback/capture и получение результата создания
  ресурсов, если для него нужна GPU-работа.
- Attach/detach/resize платформенной цели через отдельный adapter.

Это смысловой контракт, не окончательная C++-сигнатура. Не фиксируем сейчас
длинный набор методов, который придётся механически повторять для backend.

### 5.2. Состав конфигурации

| Группа | Данные |
| --- | --- |
| Ссылки | Модель, размещения, камера и цель вывода |
| Режим | Lit/PBR, Unlit, wireframe, normals, UV, depth; дополнительные debug modes по мере реализации |
| Материалы | Обычные материалы либо объявленный material/shader override |
| Качество | Render scale, AA/sample count, запрос HDR/LDR; фактически применённые настройки возвращаются отдельно |
| Постобработка | Упорядоченный список поддерживаемых effects, exposure и tone mapping |
| Просматриваемый результат | Output id, aspect/channel, параметры визуализации |
| Overlays | Grid/axes/bounds, выделение, annotation markers; независимое включение |

Backend, adapter и queues в `RenderViewConfig` не входят: это конфигурация
всего renderer при bootstrap. Переключение backend — пересоздание runtime
с восстановлением ресурсов, а не изменение поля в середине прохода.

`requested settings` и `effective settings` различаем. Например, запрос
HDR на неподдерживаемом устройстве даёт LDR плюс причину fallback, а не
включённый в UI HDR, которого фактически нет. Невозможный custom shader
или несуществующий output возвращает ошибку, а не произвольную замену.

## 6. Устройство, возможности и команды

Владелец runtime создаёт Device на render thread. При Auto проверяются Vulkan
1.1 с классическими пайплайнами и GLES 3.0. Устройство живёт независимо от смены Android
Surface. Отладочный режим и логирование задаются при запуске. Renderer использует
`SupportsExtension`, лимиты и точные проверки image configuration для выбора
эффектов и разрешений. Подробности в [контракте Device](rhi.md#device).

Независимый CommandBuffer поддерживает запись без окна. Vulkan кодирует команды
напрямую, GLES выполняет линейный поток при Submit. Одна graphics queue,
2–3 слота, по умолчанию два. Пулы, fences и semaphores скрыты. Для оконной
работы в Submit передаётся приобретённый кадр. Результаты GPU-операций приходят
через [OnComplete](rhi.md#commands). Барьеры между проходами задаёт renderer,
за переходы swapchain отвечает backend. Правила отката определяет
[StateRollback](rhi.md#barriers).

## 7. RAII и владение ресурсами

- Логические mesh, material и texture сохраняют данные для восстановления.
  В RHI типизированный `Ref<T>` удерживает ресурс одного поколения устройства.
- `ResourceDependencies` добавляется по композиции для групп владения. Clear
  и RemoveIf отпускают только ссылки группы. Команды удерживают использованные
  версии ресурсов до GPU completion и завершения callbacks.
- ImageView удерживает Image, Image кеширует views без сильной обратной ссылки.
  DescriptorSet удерживает привязанные buffers, views и samplers.
- Allocation живёт внутри backend. VMA и драйвер GLES управляют размещением.
  Состояние памяти наблюдается через MemoryStats. TrimMemory освобождает
  неиспользуемые внутренние ресурсы по возможности.
- При выходе прекращаем приём работы, заканчиваем операции вывода и GPU,
  выдаём результаты отменённых запросов и освобождаем нативные объекты.
  [Граф владения и shutdown](rhi.md#ownership).

## 8. Storages, CPU-данные и восстановление

Логические ресурсы mesh, texture, shader и material лежат над `Device`.
Они содержат descriptors, metadata, зависимости, restore policy и ссылки
на GPU-ресурсы. Состояние размещений, камеры и вида принадлежит renderer.
Нативные типы GL/Vulkan остаются в backend.

Чтобы не перевернуть зависимость слоёв, общий core обращается к абстрактному
`ResourceSourceProvider`: source key → асинхронно подготовленные resource
data и source pin. Прикладной asset/cache слой реализует этот контракт,
знает glTF и проверяет версию исходника. Renderer не импортирует `viewer/`,
не разбирает Android URI и не вызывает glTF loader из render loop.

### 8.1. Данные статической модели

После успешного upload большие upload arrays можно освобождать.
Переключение normals/wireframe/PBR не должно перечитывать всю модель
и заново загружать уже существующие GPU buffers.

Оставляем небольшие данные, нужные постоянно: bounds, layouts, part ranges,
restore descriptors, source mapping и параметры материалов. Полная
геометрия для CPU picking/BVH загружается или строится по необходимости
на worker; её cache имеет отдельный бюджет. Готовый BVH сам занимает память:
«освободили upload vertices» не означает «picking ничего не хранит».

### 8.2. Restore policy

| Политика | Применение |
| --- | --- |
| `KeepCpuData` | Небольшие/процедурные данные, которые нельзя надёжно получить иначе |
| `ReloadFromCache` | Геометрия, изображения и shader assets с локальным воспроизводимым источником |
| `RecreateEmpty` | Временные targets, depth buffers и другие заново вычисляемые данные |

`ReloadFromCache` ссылается на контролируемую приложением локальную копию
asset и её версию/hash, а не на сетевой URL или потенциально потерянный
доступ к исходному Android document URI. Пока источник нужен живому ресурсу,
cache pin не позволяет его удалить; альтернативно ресурс явно теряет
восстанавливаемость, о чём приложение уведомляется.

Процедурный mesh без сохранённого источника должен либо удерживать CPU
данные, либо записать воспроизводимое представление в cache. Восстановить
ресурс «из ничего» нельзя. Потеря или повреждение источника даёт `Failed`
и понятную ошибку, а не зависший `Restoring`.

### 8.3. Потеря device/context

1. Приостанавливаем submission, меняем device generation, инвалидируем
   native handles и незавершённые GPU-запросы.
2. Логические refs/asset identity могут сохраниться; затронутые ресурсы
   получают `Restoring`.
3. Workers готовят данные из cache, backend пересоздаёт device/context.
4. Восстанавливаем зависимости: layouts, shaders, buffers и images, затем views,
   descriptor sets и attachments; после готовности возобновляем вывод.
5. Незавершённые readback/pick requests завершаются или отменяются явно,
   а не остаются навсегда без ответа.

При реально потерянном GLES context старые GL handles забываются без
попытки удалить их в новом context. Простое уничтожение window surface
не считаем автоматически потерей device. При возможности сохраняем context;
если без window нельзя сделать его current, используем поддерживаемый
pbuffer/surfaceless path либо откладываем GPU-операции до reattach.

## 9. Потоки и модель обновления

Предлагаемый default для ранее открытого вопроса об обновлениях:
упорядоченные update batches с применением на границе кадра.

```text
UI / application       workers                         render thread
  |                       |                                  |
  | submit UpdateBatch    |                                  |
  +--------------------------------------------------------->|
  |                       | immutable decoded data / BVH     |
  |                       +--------------------------------->|
  |                       |                    apply updates |
  |                       |                    build frame   |
  |                       |                    GPU commands  |
  |<------------------------- results / events / snapshots ---+
```

- Публичный adapter принимает запросы с application thread; storage и
  внутренний server state изменяются только на render thread.
- Внутри producer сохраняется порядок. Между producers порядок задаёт
  очередь; зависимые операции передаются одним batch или с явной зависимостью.
- Batch применяется до построения следующего кадра. Валидация не должна
  оставлять наполовину применённую логическую настройку; результат принятия
  batch и готовность затронутых GPU-ресурсов — разные события.
- Неизменяемый payload владеет данными: `span` на временный Kotlin/JNI buffer
  нельзя сохранить для будущего upload без копирования или передачи владения.
- Результаты workers содержат resource/asset generation и revision запроса.
  Устаревший decode/BVH не заменяет данные уже выбранной другой модели.
- Снимки статистики и ответы возвращаются асинхронно. Синхронный getter
  не заставляет UI ждать render thread.

Не копируем всю модель на каждый кадр. Применяем изменения к render-thread
state и сохраняем только нужные для кадра/query снимки. Не требуем lock-free
очереди в первой реализации; простой корректный dispatcher предпочтительнее
сложного собственного job framework.

Обычный кадр не делает `glFinish`/device-idle. Специальные lifecycle barriers
и shutdown рассматриваются отдельно.

Render-thread confinement не означает, что GPU уже закончил предыдущий
кадр. Изменяемые uniforms и instance arrays используют per-frame allocations,
ring buffers или resource renaming: не перезаписываем память, которую ещё
читает GPU. FrameContext удерживает именно использованные версии device
ресурсов/параметров; одной ссылки на изменяемое состояние сцены для этого недостаточно.

## 10. Геометрия, координаты и цвет

### 10.1. Формат геометрии

У mesh есть описанный vertex layout, а не единственная навечно зашитая
структура `Vertex`. Базовые данные: positions, indices, normals, UV;
по необходимости tangents и vertex colors. Первоначально рендерим
статические triangles; lines/points используются для debug geometry.
Внутренние index buffers — 16 или 32 bit с проверкой диапазонов.

Importer приводит исходные представления к поддерживаемому формату,
проверяет конечность чисел, bounds, диапазоны индексов и атрибутов.
Неподдерживаемые topology/extensions/skinning/morph targets сообщаются явно;
наличие glTF loader не означает автоматическую поддержку всей спецификации.

Для glTF при отсутствии normals генерируем flat normals и не используем
исходные tangents; для normal mapping при нужных UV/normals подготавливаем
согласованный tangent space, ориентируясь на MikkTSpace. Не выполняем
неоговорённое сглаживание, weld или упрощение топологии.
[Источник: glTF 2.0 — meshes](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#meshes).

Разделение вершин для normals/tangents и перепаковка buffers сохраняют
отображение на исходные part/primitive/triangle. Это необходимо для
стабильных аннотаций. Изменение topology потребует отдельного versioning
и переноса anchors; сейчас это не поддерживаем.

### 10.2. Единая система координат

| Параметр | Конвенция |
| --- | --- |
| Мир | Right-handed, `+Y` вверх |
| Масштаб и углы | Метры и радианы |
| Камера | Локальный forward `-Z`, right `+X`, up `+Y` |
| Ориентация glTF asset | Front `+Z`; это не направление взгляда камеры |
| Front face | CCW; mirrored transforms учитываются отдельно |
| Матрицы | GLM, column vectors, `world = T * R * S`; порядок операции документируется API |
| Нормали | Inverse-transpose линейной части model transform с последующей нормализацией |
| UV | Конвенция glTF: начало сверху слева; импорт, sampling и picking используют одно правило |
| Normal map | Tangent-space `+Y`; знак handedness берётся из `tangent.w` |

Конвенции asset и камеры согласованы с glTF, но не требуют копировать его
файловое представление внутрь renderer.
[Источник: glTF — coordinate system и materials](https://registry.khronos.org/glTF/specs/2.0/glTF-2.0.html#coordinate-system-and-units).

Negative/nonuniform scale учитываем в culling, tangent basis и picking.
Сингулярный transform нельзя корректно инвертировать: его отклоняем либо
явно помечаем непригодным для соответствующей операции, не вычисляем NaN.

CPU-конвенцию сцены не меняем в зависимости от backend. В projection/output
adapter явно учитываем GLES NDC depth `[-1, 1]`, Vulkan depth `[0, 1]`,
различия направления framebuffer Y и presentation. Не добавляем случайные
Y-flip в importer, input и каждый shader одновременно.

GLM совместим с обеими depth-конвенциями: выбираем, например,
`perspectiveRH_NO`/`perspectiveRH_ZO` явно. Глобальный
`GLM_FORCE_DEPTH_ZERO_TO_ONE` для всех backend не используем.
[Источник: GLM 1.0.1 — matrix_clip_space](https://github.com/g-truc/glm/blob/1.0.1/glm/ext/matrix_clip_space.hpp).

Во всех проходах действует Reverse-Z. Near отображается в 1, far в 0.
Очищаем depth значением 0. Предпочитаем Depth32Float при поддержке.
Сравнение GreaterOrEqual, для совпадающей геометрии после prepass возможно
Equal. Учитываем конвенцию в проекции, реконструкции позиции, SSAO, тенях,
визуализации и построении луча. GLM-структуры проверяем по offsets и alignment
до копирования в GPU blocks.

### 10.3. Цветовой pipeline

- Освещение и смешивание выполняются в linear space.
- RGB base color/emissive textures декодируются из sRGB; alpha и данные
  metallic/roughness, normal, occlusion остаются линейными.
- HDR scene color хранится в подходящем float target только при поддержке
  нужного набора sampling/rendering/blending capabilities.
- Для SDR выполняется tone mapping при необходимости и ровно одно
  linear → sRGB/display encoding преобразование.
- Raw data outputs не получают художественный tone mapping автоматически:
  у normals, depth, UV, integer IDs собственная визуализация.

Правила цвета материалов соответствуют базовой модели glTF.
[Источник: glTF material schema](https://github.com/KhronosGroup/glTF/blob/main/specification/2.0/schema/material.schema.json),
[metallic-roughness schema](https://github.com/KhronosGroup/glTF/blob/main/specification/2.0/schema/material.pbrMetallicRoughness.schema.json).

SDR-вывод не означает отсутствие внутреннего HDR. HDR-дисплей, wide gamut,
Android dataspace и platform HDR metadata — отдельная будущая интеграция.
Не выдаём внутренний float framebuffer за поддержку HDR-экрана.

LDR fallback тоже имеет объявленный encoding. Нельзя записать неограниченный
linear HDR в UNORM, потерять highlights при clamp и затем обещать полноценный
HDR tone mapping. Для LDR пути преобразование яркости выполняется до
ограничивающего store; HDR-зависимые эффекты и raw HDR outputs недоступны.
Конкретный tone mapper и его параметры — сменяемый implementation default,
не часть архитектурной границы.

## 11. Материалы, shaders и освещение

### 11.1. Минимальный материал

Встроенный PBR preset: base color factor/texture, metallic и roughness,
normal map и scale, occlusion, emissive factor/texture, double-sided,
alpha mode и alpha cutoff. Поддерживаем `Opaque`, `Mask` и `Blend`.
Material хранит bindings и параметры, не геометрию.

Поддержку расширений glTF вроде transmission, clearcoat, sheen, volume
не подразумеваем. Для них позже потребуется явное расширение preset,
shader interface и capability проверок.

`Blend` рисуется после opaque/mask, с depth test, обычно без depth write
и с back-to-front сортировкой. Это приближённая object/primitive сортировка:
пересекающиеся прозрачные поверхности не становятся автоматически
корректными без OIT/сортировки треугольников. Соглашение о straight или
premultiplied alpha фиксируется на границе прохода и не смешивается
между материалом, postprocess и Android compositing.

### 11.2. Shader contract

Shader содержит backend variant и описание интерфейса:

- vertex attributes и instance attributes;
- uniform blocks/параметры и texture/sampler bindings;
- требуемые стадии, features и output locations/formats;
- поддерживаемые режимы использования, включая instancing;
- ограничения picking при vertex deformation/discard.

Общие semantics: frame/view data, camera, light/environment, model/normal
transform и material parameters. GLES отражает их в своих uniforms/UBO,
Vulkan — в соответствующих bindings. Нативные binding objects UI не видит.

Общий исходник GLSL 450 компилируем glslc, проверяем spirv-val и переводим
в GLSL ES через SPIRV-Cross. При сборке получаем metadata для проверки явных
DescriptorSetLayout и PipelineLayout. Vulkan создаёт модули шейдеров и кеширует пайплайны, GLES
линкует программы по комбинациям стадий. Push constants ограничены 128 байтами,
в GLES для них резервируем UBO. Шейдеры и общие includes находятся в
`renderer/shaders/`, результаты генерации в каталоге сборки.
[Профили и требования к shader assets](rhi.md#shaders).

Новый shader сначала проверяется и компилируется как candidate. Только
успешный результат заменяет активный вариант; compile/link errors возвращаем
с диагностикой. CPU-подготовка возможна на worker, GPU compilation в GLES —
на render thread с current context. Не вводим hidden filesystem includes
или собственный runtime shader compiler для чужого backend.

Debug overrides используют встроенные shaders. Для custom vertex deformation
или alpha discard debug/picking могут не совпасть с итоговым изображением;
эта возможность указывается в shader contract, а не угадывается renderer.

### 11.3. Свет и управление объектом

Первоначально достаточно одного `DirectionalLight` и отдельного
`Environment`. Point/spot lights, shadow maps и multiple light lists
не входят в первый проход реализации.

Предлагаемый default для инспектора: объект неподвижен, камера вращается
вокруг него; направленный свет расположен условно сверху-сбоку в мировых
координатах. Отдельный контроллер позволяет вращать свет, не вращая объект.
Это даёт стабильные annotation anchors и позволяет изучать освещение.

Поворот самого объекта/auto-rotate остаётся прикладным transform animation,
не свойством renderer. Anchor хранится в локальных координатах, поэтому
корректно следует и за таким поворотом. В режиме постановки аннотаций
предлагается останавливать auto-rotate. Camera-relative light — возможная
настройка приложения, но не скрытое поведение `DirectionalLight`.

Один directional light не заменяет непрямое освещение для PBR: особенно
заметно это на металлах. `Environment` предусматривает IBL irradiance/
prefiltered reflections и соответствующие lookup data. На раннем этапе
допустим явно упрощённый ambient, но это не обещание эталонного glTF look.
Подготовка environment maps — asset preparation, не обязательный prepass
каждого кадра.
[Справка: Filament — image-based lighting](https://google.github.io/filament/main/filament.html#lighting/imagebasedlights).

## 12. Проходы, режимы и построение кадра

### 12.1. Небольшой forward renderer

Основная схема — forward с отдельным G-buffer. Его объём зависит от
эффектов и инспекции. Глубина и нормали нужны для геометрических проходов,
object ID можно включить для выделения. При отсутствии потребителей
дополнительных outputs допускается облегчённый путь. Сохраняем CPU picking.

```text
apply updates / completed jobs → acquire при экранном выводе
  → camera, visibility, draw list, batching
  → shadows при необходимости
  → G-buffer opaque + mask → опциональные resolve и SSAO
  → forward opaque с готовой глубиной → sorted alpha blend
  → postprocess, tone mapping либо визуализация выбранного output
  → overlays → submit → present либо offscreen completion
```

[Пример forward pass и правила Reverse-Z](rhi.md#frame).

Точный tone mapping stage различается для HDR/LDR пути. В схеме показаны
логические этапы, а не обязательные отдельные framebuffer switches.
Backend/renderer может объединять совместимые операции, сохраняя контракт.

Обычный final color не обязан проходить дополнительное копирование через
инспектор: прямой путь допустим. Режим просмотра промежуточного output может
добавлять проход или продлевать lifetime attachment; это отражается в stats.

Препроцессинг разделяем на три вещи:

1. Decode, normals/tangents, BVH — подготовка asset на CPU/workers.
2. Visibility, sorting, сбор draw list — CPU-подготовка конкретного кадра.
3. Дополнительные GPU passes — только под конкретную функцию: shadows,
   object IDs, эффект и т. п. Абстрактного обязательного `Preprocessor` нет.

### 12.2. Режимы изображения

Lit/PBR использует материалы и свет. Unlit выводит базовый цвет без
освещения. Normals/UV/depth используют соответствующий debug shader или
visualizer. Render mode — способ построения изображения; `RenderOutput`
— конкретный результат прохода. Это разные переключатели.

Wireframe не реализуем через desktop `glPolygonMode`: в GLES 3.0 такого
API нет. Для первого backend возможны barycentric edge shader с отдельно
подготовленным layout либо index buffer рёбер и line pass. Выбор относится
к реализации; ограничения толщины линий, скрытых рёбер и overdraw показываем
честно. Solid + edges и чистый wireframe могут иметь разную стоимость.
[Источник: OpenGL ES 3.0 specification](https://registry.khronos.org/OpenGL/specs/es/3.0/es_spec_3.0.pdf).

### 12.3. Производительность и 1000 экземпляров

Geometry/material GPU-ресурсы разделяются между экземплярами.
`MeshInstanceBatch` передаёт массив transforms, не копии vertex buffers.
Batching возможен при совместимых mesh part, shaders, RenderingState, material bindings
и visibility settings. Custom shader должен поддерживать instance inputs.

Для сравнения предусмотрены явные policies `Individual` и `Instanced`;
не скрываем автоматический batching, когда пользователь измеряет именно
число объектов/draw calls. Прозрачность может потребовать раздельной
сортировки и разрушить batching; 1000 blended объектов не обещают один draw.

Предлагаемый default: CPU frustum culling по bounds; для 1000 instances
допустим простой обход, без обязательного сложного world BVH. Mesh BVH
для picking — другая структура. Batch элементы сохраняют идентичность
при перестановке transforms.

Stats: frame time, CPU update/build/submit time, draw/instance/triangle
counts, фактические настройки и доступные оценки памяти. GPU time — только
при поддержке корректных timestamps, иначе `unavailable`, не ноль.
Benchmark фиксирует камеру, разрешение, batching policy и warmup;
инспекция attachment/readback может искажать результаты и отмечается отдельно.

Предлагаемый default scheduler: on-demand для неподвижного инспектора,
continuous при жесте, animation и benchmark. Используем platform frame
pacing/vsync, а не постоянный sleep на 16 ms.

## 13. Render outputs, attachments и postprocess

### 13.1. Что показывается в расширенном меню

Пользователь выбирает не сырой GL framebuffer handle, а опубликованный
`RenderOutput`. Например: main scene color, main depth, результат конкретного
postprocess effect. Normals доступны как output только если соответствующий
проход действительно их сформировал; forward renderer не создаёт normals
attachment автоматически ради наличия пункта меню.

`RenderOutputInfo` содержит:

- логический id, имя pass и attachment/aspect;
- формат, размер, samples, color encoding или тип данных;
- depth/projection metadata для корректной визуализации;
- допустимые каналы и параметры visualizer;
- доступность inspection/readback и совместимость с scene picking;
- generation набора outputs, чтобы обнаружить устаревший выбор после resize
  или смены плана проходов.

Имена вроде `Main.Color0`, `Main.Depth`, `Bloom.Result` иллюстрируют semantics,
а не фиксируют обязательную конфигурацию framebuffer. Назначение слотов G-buffer
определяет конкретный проход, UI использует metadata.

### 13.2. Lifetime и визуализация

Render target pool может переиспользовать transient textures только после
последнего читателя и завершения нужной GPU-работы. Если пользователь смотрит
промежуточный output, renderer сохраняет его до visualizer/capture либо
инспектирует до перезаписи. Одного списка labels недостаточно, если данные
attachment уже затёрты следующим проходом.

Один texture нельзя произвольно читать и одновременно записывать как
тот же attachment. Для postprocess используем раздельные inputs/outputs,
ping-pong targets или разрешённую backend технику с явным контрактом.

Visualizer понимает RGB/R/G/B/A, signed normals, линейный/нелинейный depth,
HDR exposure, integer IDs. Depth не отображаем как обычный sRGB color.
Для MSAA нужен поддерживаемый resolve/inspection path; depth/stencil
sampling и readback не считаем доступными на любом устройстве.
Неподдерживаемый output/канал в UI отключается с причиной.

Оверлеи инспектора рисуются поверх выбранного результата и не модифицируют
его raw attachment. Для снимка можно выбрать raw output, display image
или display image с overlays — это разные запросы.

### 13.3. Capture/readback

Readback асинхронный, привязан к output generation и frame/submission.
Задаётся, нужны raw typed values или display-encoded pixels. Snapshot
удерживает/copy-ит нужный результат до освобождения transient target.
Формат и цветовое пространство файла не угадываются по расширению.
При resize/loss/cancel возвращается определённый статус, не данные другого
случайно переиспользованного framebuffer.

## 14. Picking и аннотации

### 14.1. От Android tap до renderer

1. UI сначала обрабатывает меню, swipe-панели и gesture recognition.
2. В режиме аннотаций tap по существующему marker выбирает его; иначе
   начинается запрос выбора поверхности. Orbit/pinch не считаются tap.
3. Adapter переводит точку в координаты фактического изображения RenderView,
   исключая UI insets/letterbox. Снаружи изображения возвращается miss/invalid,
   не принудительный clamp на край модели.
4. На границе [Inspector](../android/app/src/main/java/dev/pocketscene/app/contracts/Inspector.kt)
   PickRequest содержит id, frame, u и v с началом сверху слева.
   Идентификатор вида и правила выбора остаются внутри A.
5. Результат приходит асинхронно и проверяется приложением на актуальность.

Для render scale применяется отображение display image → render image.
Не используем Android dp как GPU pixel coordinates. Один Y-flip выполняет
координатный adapter, а не произвольные слои независимо друг от друга.

### 14.2. CPU picking

Исходно выбираем ray casting: camera ray → instance bounds → mesh BVH →
triangle hit. BVH общей геометрии разделяется всеми 1000 экземплярами,
а не копируется вместе с каждым transform. Построение — на worker,
по запросу; готовность отражается в async query state.

Луч переводится в local space instance. При nonuniform/negative scale
нельзя сравнивать нормализованные local distances как world distances:
hit points/параметры приводятся к единой системе. Обратные грани и
double-sided policy согласуются с видимостью материала.

Выбираем ближайшее допустимое попадание; hidden/filtered instances
не участвуют. Учитываем camera near/far clipping и ту же visibility policy,
что в изображении. Для batches результат содержит устойчивую element
identity, а не только изменяемый индекс в массиве.

### 14.3. Материалы и пределы точности

| Случай | Политика |
| --- | --- |
| Статический opaque mesh | Геометрический CPU hit по видимым сторонам |
| Alpha mask | Проверяем alpha factor/texture/cutoff; при discard ищем следующее попадание |
| Alpha blend | Предлагаемый default: пропускать; опционально выбирать ближайшую прозрачную поверхность по явной policy |
| Wireframe | Выбираем исходную поверхность треугольника, а не только нарисованные линии |
| Custom deformation/discard | Approximate geometry picking либо `Unsupported`, в зависимости от запрошенной точности |
| Несовместимый diagnostic output | Нет scene picking; вместо него может быть отдельный pixel inspector |

Для mask нужны CPU alpha data и согласованные UV transforms/wrap.
Совпадение с GPU mip/filter/derivative sampling на границе не гарантируется;
результат содержит уровень точности. Для blend «ближайшая поверхность»
не равна физически однозначному объекту итогового смешанного пикселя.

CPU не может выполнить произвольный пользовательский vertex/fragment shader.
При необходимости точного выбора таких объектов позже добавляется GPU/hybrid
picking с отдельным контрактом, но обязательного ID-pass на каждом кадре нет.

Если postprocess меняет геометрию изображения, требуется объявленное обратное
coordinate mapping, иначе scene picking для такого output отключён.
Shadow map, texture thumbnail или raw arbitrary attachment не притворяется
тем же экранным изображением камеры.

### 14.4. Frame consistency и ответ

Pick привязан к snapshot camera/instance transforms и resource revisions
того кадра, для которого сформирован token. Храним ограниченное число
необходимых снимков/refs, а не бесконечную историю сцены. Если snapshot уже
недоступен или asset изменился, возвращаем `StaleFrame`/`Cancelled`.
Не применяем старое попадание к уже выбранной новой модели.

Адаптер публикует FrameToken после успешного Present доступного для выбора
вида. Завершение импорта и Submit сами по себе этого не гарантируют.
Физическое время появления пикселя на дисплее не измеряем.
[Правила смены кадра](integration.md#кадр-нажатие-и-метки) общие для A и B.
Для стабильного UX в annotation tool останавливаем auto-rotate и не ставим
новые anchors посреди camera gesture.

Kotlin PickResult возвращает исходный запрос и Hit с SurfaceAnchor либо
NoHit с причиной MISS, CANCELLED, STALE_FRAME, UNSUPPORTED или ERROR.
Внутренний результат A может дополнительно содержать instance, mesh, part,
координаты, normal, UV, расстояние и точность.
Состояние «запрос принят/ещё выполняется» не смешивается с финальным miss.

### 14.5. Что хранит аннотация

B сохраняет assetVersionId и [SurfaceAnchor](../schemas/README.md#аннотация-и-совместный-просмотр)
с исходными nodeIndex, primitiveIndex, triangleIndex и тремя весами.
В эту запись не входят внутренние part, instance, GPU handle и координаты
экрана. Общие метки разрешены при одном размещении модели.

Renderer получает облегчённые overlay anchors, проецирует их и может
рисовать 3D markers с depth test. Текст, автор, статус и persistence
остаются у приложения. За камерой/вне clip range marker скрывается.
Hide/fade/x-ray occlusion — явная настройка overlay.

Для будущих подписей Kotlin понадобится передача проекции с frame token. Если требуется
точное скрытие текста по GPU depth, нужен отдельный механизм получения
visibility, не бесплатный синхронный readback каждого marker каждый кадр.
Для первого варианта достаточно GPU marker с depth test и явно выбранной
политики UI labels.

## 15. Surface lifecycle, синхронизация и ошибки

Состояния surface: detached/ready/suspended; нулевой размер и background
не считаются ошибкой модели. При resize пересоздаём зависимые targets,
обновляем output generation и освобождаем старые attachments после их
последнего использования. ModelAsset сохраняется. Для одного окна обновляется поколение Swapchain.
При смене окна уничтожается сам Swapchain, Device живёт независимо.
[Acquire, Submit, Present, Discard и retirement](rhi.md#presentation).

Android adapter удерживает native window до подтверждённого detach.
`surfaceDestroyed` должен завершиться только когда render thread больше
не обращается к уничтожаемому surface; обычной отправки сообщения
«когда-нибудь detach» недостаточно.
[Источник: Android SurfaceHolder.Callback](https://developer.android.com/reference/android/view/SurfaceHolder.Callback).

GPU completion не равно завершению presentation. Backend отдельно управляет
swapchain images, presentation synchronization и их retirement; submit fence
сам по себе не доказывает, что presentation engine закончил использовать
все связанные объекты.
[Источник: Vulkan Guide — swapchain semaphore reuse](https://docs.vulkan.org/guide/latest/swapchain_semaphore_reuse.html).

Ошибки имеют category/code, resource/request id и диагностическое сообщение:
invalid/stale handle, invalid data, unsupported capability, shader error,
asset/cache failure, surface unavailable, out of memory, device lost,
cancelled/stale request. Ожидаемые validation errors не должны вылетать
неперехваченным C++ exception через JNI или убивать render thread.

Для неготового resource выбираем объявленное поведение: сохранить предыдущую
готовую модель/материал, показать loading/error state либо пропустить draw
с диагностикой. Молчаливое рисование другим shader с неверными bindings
не является корректным fallback.

## 16. Границы исходников и сборки

| Область | Что содержит |
| --- | --- |
| `renderer/include/pocketscene/core/` | Ref, ResourceDependencies, logging, profiling |
| `renderer/include/pocketscene/rhi/` | Публичные интерфейсы, типы и descriptors |
| `renderer/src/rhi/` | Фабрика, общая проверка контрактов, GLES и Vulkan |
| `renderer/shaders/` | Исходные GLSL 450 и общие includes |
| `renderer/tests/` | Контракты, ошибки, GPU-проверки и offscreen |
| `android/app/` | Compose, SurfaceView, JNI и связь с render thread |

Это целевое распределение. `PocketScene::Renderer` остаётся точкой сборки C++.
UI и код сцены не зависят от конкретного драйвера. Инструменты генерации
шейдеров запускаются на хосте.

## 17. Соответствие текущему прототипу

Android использует SurfaceView и отдельный render thread. Preview хранит на CPU
процедурный узел-трилистник и пиксели текстуры. При смене окна переиспользует
Device, при его замене восстанавливает ресурсы из этих данных. Первый проход
записывает нормали, ID и глубину Reverse-Z. Forward использует готовую глубину,
а полноэкранный проход выбирает итоговый цвет или один из трёх каналов диагностики.
Верхняя кнопка открывает отдельные пробы GLES и Vulkan.

Кнопка **Open** открывает самодостаточный GLB либо glTF 2.0 вместе с выбранными
файлами из того же каталога. В системном диалоге Android для glTF нужно выбрать
также BIN и текстуры. Вложенные каталоги при таком выборе не переносятся.
Для локальных путей на хосте поддерживаются подкаталоги внутри каталога модели.
После загрузки камера один раз кадрирует мировые границы по оси +Z и остаётся
неподвижной. При изменении размера окна кадрирование пересчитывается. Освещение
задаёт один статичный направленный источник. Play и 1000 размещений относятся
к стартовому процедурному примеру.

[Импортер](../renderer/src/scene/import.cpp) использует fastgltf, MikkTSpace и
stb_image. Он обходит выбранную сцену, переиспользует геометрию узлов, сохраняет
номера исходных треугольников при удалении вырожденных граней. Поддерживаются
статические треугольники, PNG/JPEG и базовые материалы metallic-roughness.
Для необязательных расширений используем базовый материал и пишем предупреждение.
Обязательные неподдерживаемые расширения, анимация, skinning и morph targets
приводят к отказу импорта.

[Описание семейства шейдеров](../renderer/shaders/model.json) задаёт четыре
флага входных атрибутов и начальные значения параметров материала. При сборке
генерируются 16 вариантов vertex shader и два общих fragment shader. В push
constants модели передаются матрица и ID (68 байт). Смещения параметров vec4
берутся из reflection. Каждый слот кадра получает общий UBO материалов и набор
дескрипторов на материал.

[Preview](../renderer/include/pocketscene/rendering/preview.hpp) принимает
ImportConfig. После OpenModel на render thread вызываем CollectCompleted и
PollImport до завершения. Один вызов PollImport продвигает одну порцию загрузки.
Старая модель отображается до успешной подготовки новой. При отмене или ошибке
старая модель остаётся активной. Для GLB из кеша Android с именем по SHA-256
можно удерживать одну предыдущую модель. TrimMemory освобождает эту ссылку.
Путь служит только для локальной оптимизации. Для серверного просмотра
[адаптер Inspector](integration.md) должен учитывать UUID версии отдельно.
ModelStats.triangles описывает отображаемую сцену. Серверный triangleCount
вычисляется по [исходному GLB](../schemas/README.md#профиль-glb).

По умолчанию два worker-потока, лимит подготовленных данных 256 МиБ, staging
в полёте до 32 МиБ, порция загрузки до 8 МиБ. Эти лимиты не ограничивают
суммарный RSS процесса. Уменьшение текстур при нехватке GPU-памяти выполняется
после декодирования. Для stb_image исходные пиксели должны помещаться в RAM.
При превышении лимита на декодирование загрузка завершается с ошибкой.

Аннотации, интерактивная камера и прогрессивный показ остаются на будущее.
См. [сопоставление типов и проверки](rhi.md#migration).

## 18. Этапы последующего переписывания

### A. Устройство и первый вывод

Команды, шейдеры, offscreen и Android presentation подключены. Осталась
проверка на физических Android GPU, включая Vulkan WSI с maintenance и без него.
[Результаты проверок RHI](rhi.md#migration).

### B. Локальный инспектор модели

- ModelAsset/import/cache mapping, layouts, normals/tangents и restore sources.
- PBR material, один directional light и environment baseline.
- Opaque/Mask/Blend; корректный linear/sRGB pipeline.
- HDR по capabilities + LDR fallback, внутренний HDR → SDR tone mapping.
- Lit/unlit/normals/UV/depth/wireframe, базовые overlays.
- Shared geometry, 1000 model instances, explicit instancing policy и stats.

### C. Аннотации и расширенная диагностика

- Worker BVH, asynchronous picking и устойчивые anchors.
- Политики alpha/custom shaders и frame consistency.
- Output enumeration, attachment/channel inspector, capture/readback.
- Добавление реальных postprocess stages и инспекция их outputs;
  их место в архитектуре определено, но пустые effects не создаются.
- Более полное IBL и проверка визуального соответствия glTF materials.

### Позже

HDR-дисплей, multiple RenderViews, GPU picking для деформаций,
point/spot/shadows, OIT, skinning/morphs и более сложная сцена добавляются
отдельными решениями. Наличие границы расширения не означает, что каждая
такая функция обязана попасть в первый релиз.

## 19. Проверки при реализации

| Уровень | Что проверяем |
| --- | --- |
| Identity/lifetime | Поколение Device, ref copy/move, отсутствие циклов, очистка группы при активной записи, shutdown |
| Fake device | Последовательность pass/bind/draw, resource dependencies, неподдерживаемые capabilities, deferred deletion |
| Updates | FIFO/batch consistency, owned payloads, stale worker results, failed resource creation |
| Geometry | Layout/indices, flat normals, tangent mapping, mirrored/singular transforms, source triangle mapping |
| Picking | Camera ray, nearest hit, batch identity, nonuniform scale, alpha mask, stale frame, custom shader accuracy |
| Outputs | Resize/generation, transient lifetime, channels/depth visualizer, capture до переиспользования target |
| Restore | Cache pin, отсутствующий source, procedural policy, device generation и повторное создание зависимостей |
| Реальные GLES и Vulkan | Shader compilation, PBR/Blend, sRGB, LDR/HDR fallback, frame capture; emulator и физическое устройство |
| Android lifecycle | Rotation/resize, background/resume, быстрый attach/detach, destroy во время GPU/readback работы |
| Benchmark | 1/1000 объектов, individual/instanced, реальное число draws, warmup и пометка затрат inspector |

Host tests не доказывают работоспособность EGL/GLES, а APK build не доказывает
корректность изображения. Нужны отдельные runtime smoke tests и проверка
на устройстве. Для новых backend используем одинаковые сцены и эталонные
проверки с допустимой погрешностью, а не побитовое равенство кадров.

## 20. Что ещё не является окончательным интерфейсом

Блокирующие продуктовые вопросы, выявленные при подготовке документа,
уточнены: LDR fallback нужен, Blend входит в базовый материал, HDR-дисплей
пока не нужен.

Следующие детали здесь имеют статус предлагаемых defaults, а не незаметно
приписанных обсуждению окончательных договорённостей:

- Update batches на границе кадра и конкретная форма async C++ API.
- Конкретный tone mapper, численные значения light/environment
  preset и начальная perspective camera.
- Реализация wireframe: barycentric shader или edge geometry.
- Transparent picking по умолчанию, UI label occlusion и точный набор
  первых debug/postprocess effects.
- Бюджеты asset/BVH/target caches, размер истории frame snapshots,
  детали shader interface metadata.

Эти параметры не меняют разделение слоёв и могут уточняться в соответствующих
implementation PR. Если реализация потребует отказаться от общего device
contract, владения через refs, статической геометрии, стабильных anchors
или рабочего LDR пути, это уже изменение архитектуры и требует отдельного
обсуждения.

## 21. Краткая итоговая модель

Приложение разрешает id в локальный ModelAsset и назначает размещения RenderView.
Renderer строит проходы и передаёт Device одноразовые записи. GLES и Vulkan
исполняют общий контракт. Логические и GPU-ресурсы удерживаются RAII-ссылками.

GPU lifetime учитывает незавершённые кадры, восстановление использует
явный источник данных. Picking и overlays помогают приложению ставить
стабильные аннотации, не превращая renderer в редактор или сетевой сервис.
