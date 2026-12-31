# PocketScene

PocketScene is a mobile inspector and collaborative review tool for glTF/GLB
assets. The repository includes an Android application with an interactive
native mesh preview, a backend-independent C++20 RHI, a server placeholder,
API contracts and local development infrastructure.

The repository name is still `pocket-mesh`; `PocketScene` is the working
product and CMake project name.

Start with the [three-person development guide](docs/team-handoff.md).
It maps user journeys to the graphics, backend and AI owners, with independent
first tasks, shared test data and a two-client acceptance scenario.
The [integration guide](docs/integration.md) maps Kotlin methods to HTTP
operations and covers file ownership, frame validity and review events.

## Target architecture

```text
Android (Kotlin/Compose, SurfaceView)
                 |
          JNI / native viewer
                 |
       RenderView / SceneRenderer
                 |
   Device / CommandBuffer / Swapchain
           /               \
     OpenGL ES 3.0    Vulkan 1.1 + render passes

Android client -- HTTPS/WebSocket --> C++ backend
                                           |
                              PostgreSQL + pgvector
```

The graphics module follows a deliberately small, Godot-inspired boundary:
the application owns product state, while renderer resources use typed RAII
references, not universal public RIDs. The public Scenario/World layer has been
removed from the plan. Graphics API objects must never cross the RHI boundary.

See the [RHI architecture and migration plan](docs/rhi.md) and the
[native API reference](docs/rhi-native-api.md). The public Device API supports
headless startup, capability queries and debug callbacks. Auto tries Vulkan
1.1 with classic render passes, pipelines and barriers, then falls
back to OpenGL ES 3.0. Explicit backend requests never switch APIs.
Both backends implement buffers, images, lazy views, samplers and memory
statistics. The Vulkan backend uses the bundled Vulkan Memory Allocator.
Descriptor sets retain their resources. The command queue keeps dependencies
alive through completion callbacks. Vulkan records native commands and GLES
executes a linear stream on submission. Both support offscreen rendering and
Android presentation.

## Repository layout

```text
android/                 Android application and minimal JNI integration
renderer/                C++ RHI contracts, command recording, GPU lifetime owner
shared/                  Header-only contracts for renderer and backend
server/                  C++ backend skeleton, SQL migrations and tests
ai/                      AI integration guide and first implementation tasks
schemas/openapi/         Public REST and private AI contracts
schemas/websocket/       Realtime protocol contract
schemas/examples/        HTTP, review and surface anchor fixtures
infra/                   Local development services
docs/                    Architecture and development workflow
```

Directories that have no implementation yet are intentionally not populated
with placeholder frameworks.

## Prerequisites

- CMake 3.25+
- a C++20 compiler
- Ninja
- Android Studio 2026.1.4+ with JDK 17+
- Android SDK Platform 37.0, Build Tools 36.0.0, CMake 3.31.6, and NDK 30.0.16248370
- Python 3.10+ for contract validation
- Docker with Compose for local PostgreSQL

## Build and test

```bash
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
```

The first renderer configure downloads GLM 1.0.1 and the pinned
[import dependencies](renderer/model-dependencies.cmake) for desktop and Android.
The [standalone server build](server/README.md) skips these downloads.

The backend executable is currently a compile-time skeleton, not an HTTP
server:

```bash
./build/dev/server/pocketscene-server --version
```

## Run the Android application

Open the repository root in Android Studio, wait for Gradle Sync, select the
`app` run configuration, and run it on an API 24+ device or emulator.
The first screen draws a procedural trefoil in a SurfaceView. Choose the shaded,
normals, object ID or depth view, pause rotation or switch between 1 and 1,000
placements in the demo. Use **Open** to load a self-contained GLB or select
a glTF file together with its sibling buffers and images. Imported models
use a fixed camera and one directional light. Tap the backend label to probe OpenGL ES and Vulkan separately.
The preview uses its own render thread. Debug builds route
available driver messages and groups to `PocketScene.GLES` and `PocketScene.Vulkan`.

```bash
adb logcat -s PocketScene PocketScene.GLES PocketScene.Vulkan
```

Host tests inject allocation, submission and device failures into the same
command queue used by the application. Optional EGL/GLES and Vulkan tests
exercise native drivers. Vulkan tests require Vulkan headers, the loader and
a driver such as Mesa Lavapipe. Khronos validation is optional.

```bash
cmake --preset dev -B build/vulkan -DPOCKETSCENE_ENABLE_HOST_VULKAN=ON
cmake --build build/vulkan
ctest --test-dir build/vulkan -R '^renderer[.]' --output-on-failure
```

Enable `POCKETSCENE_ENABLE_HOST_GLES` for the matching GLES tests. The compute
tests run a `+1` dispatch and verify readback on completion when supported
(GLES 3.1+ or Vulkan). See the [build and test guide](docs/rhi-native-api.md#startup-tests)
for shader regeneration, validation and headless presentation.

GLM remains the math dependency. The planned scene convention is right-handed,
camera forward -Z, metres and radians, with backend-specific projection adapters.

For command-line builds, create the machine-local `local.properties` file if
Android Studio has not already done so:

```properties
sdk.dir=/absolute/path/to/Android/Sdk
```

Then build and install the debug APK:

```bash
./gradlew :android:app:assembleDebug
./gradlew :android:app:installDebug
```

The APK is written to
`android/app/build/outputs/apk/debug/app-debug.apk`. `local.properties` is
intentionally ignored because SDK paths differ between machines. The Gradle
build pins all other tool versions and builds both `arm64-v8a` and `x86_64`.

## Validate contracts

Create a disposable virtual environment and install the pinned validation
tools:

```bash
python3 -m venv .venv
.venv/bin/pip install -r tools/requirements.txt
.venv/bin/python tools/contract_samples.py
.venv/bin/python tools/validate_contracts.py
.venv/bin/python tools/test_contract_mock.py
bash tools/check_migrations.sh
```

REST is described by OpenAPI 3.1. WebSocket messages use JSON Schema. These
contracts are provisional: breaking changes are allowed before the first
mobile integration, but must be made in `schemas/` before implementation.
See [protocol semantics and local HTTP mocks](schemas/README.md),
[building the server without graphics](server/README.md) and
[working with the AI service](ai/README.md).

## Local database

```bash
cp .env.example .env
docker compose -f infra/compose.yaml up -d postgres
docker compose -f infra/compose.yaml down
```

PostgreSQL is exposed on `localhost:5432` by default. The Compose environment
is for development only. Existing volumes require a
[separate migration step](server/README.md#миграции).
Binary assets use a local filesystem directory during the first vertical
slice. An S3-compatible service will be selected when upload/storage code is
implemented.

## Development workflow

1. Update `main`, then create a short-lived branch matching
   `<type>/<kebab-case-description>`; never develop directly in `main`.
2. Change OpenAPI or WebSocket schemas first when crossing a component boundary.
3. Implement the smallest vertical slice and add tests.
4. Run the same commands as CI locally.
5. Open a pull request to `main`; direct pushes, force pushes, and deletion of
   `main` are forbidden.

See [docs/development.md](docs/development.md) for branch rules, contract
changes, and the definition of done.

## Current scope

The first end-to-end milestone is:

```text
download/open GLB
        -> create render resources
        -> display hierarchy and model
        -> enable wireframe/normals
        -> pick a triangle
```

Backend, collaboration and search development can proceed in parallel using
the fixtures. The local inspector remains the first graphics milestone.
Image-to-3D generation is an optional follow-up.

## License

MIT. See [LICENSE](LICENSE).
