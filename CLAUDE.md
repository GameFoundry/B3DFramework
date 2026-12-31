# CLAUDE.md

## Project Overview

bsf (Banshee 3D Framework) is a multi-threaded game engine framework written in C++20. It uses a plugin-based architecture with rendering backends (Vulkan, DirectX 12, Metal), physics (PhysX), audio (OpenAudio, FMOD), and a C# scripting system.

## Build System

CMake 4.2 or newer. Windows builds require Visual Studio 2026 with the v145 toolset. Configure from the repository root into `Build/`:

```bash
cmake -S . -B Build -G "Visual Studio 18 2026" -A x64
cmake --build Build --config RelWithDebInfo
```

Binaries go to `Build/bin/x64/<Config>`. Main targets are **bsf** (framework library) and **UnitTestRunner** (unit tests; prefer the `run-tests` skill to run it).

When running any engine executable unattended (examples, UnitTestRunner, BansheeCookTool), always pass `--headless` and `--unattended`.

## Memory Allocation

- `B3DNew`/`B3DDelete` instead of `new/delete`, `B3DAllocate/B3DFree` instead of `malloc/free`
- Avoid dynamic memory allocations whenever possible
- Use FrameAllocator for temporary heap allocations
- Function-local temporary containers use the frame allocator variants (FrameVector, FrameUnorderedMap, FrameSet, etc.) instead of Vector/UnorderedMap/Set, inside a FrameAllocatorScope so their memory is released when the function ends
- Re-use temporary containers (e.g. Vector, TArray). Allocate them as class members instead of locally in functions, so their memory can be re-used.
- Use TInlineArray when allocating past a certain count is unlikely

## Code Style and Conventions

Match the surrounding code. The rules below are the ones most often gotten wrong.

### Naming

- **No abbreviations** in any name. Spell the type noun out: `Parameters` not `Params`, `Information` not `Info`, `Description` not `Desc`. Name loop indices (`elementIndex`, not `i`) and counts (`cutRangeCount`, not `numCutRanges`).
- **Locals** are camelCase and named for the thing they hold or build, including that noun: `TextureCreateInformation inputTextureCreateInformation;`, `inputTexture` (not `inputInfo`, not bare `input`), `rigidbodySceneObject` (not `rbSO`).
- **Methods and types** say what they do or hold, and where they fit in the flow, so the flow can be followed from the calls alone. This includes private methods and internal structs. Avoid names that fit any class, such as `Schedule`, `Prepare`, `Complete` or `Request`. In a GPU loader these became `QueueUpload()`, `AssignDestinationMemory()`, `QueueCopyOrReportResult()` and `Upload`.
- **Output parameters**: prefix with `out` for any parameter the function writes through — non-const reference, pointer, or array out-param (e.g., `outVariation`, `outRGBA`, `outSource`).
- **Lambdas**: prefix with `fn`, explicit captures only (e.g., `auto fnProcess = [this, &data](int x) { ... }`). Same rule applies to any other local, member or parameter callable.
- **Smart pointers**: `TShared<T>` / `TUnique<T>`, created with `B3DMakeShared` / `B3DMakeSharedFromExisting` / `B3DMakeUnique`. Return `TShared` by const reference whenever possible.

### Code

- All types must provide constructors; do not use aggregate brace initialization anywhere.
- Never use `dynamic_cast` (the engine is built without C++ RTTI on some platforms).
- Never delete a field from an RTTI type or change what its ID stores. Comment out the old `B3D_RTTI_MEMBER*` line so it stays visible that the ID was used, and give any replacement a new ID. Never re-use an ID, because existing saved data still holds values under it.
- Don't surround single-line blocks with `{}`.
- Do not introduce private or internal helper methods with only one caller; inline the code at the call site with a short implementation comment instead. Such helpers are hard to name meaningfully, and the reader has to jump between them to follow the flow. The exception is a method that mirrors a sibling and makes the code symmetric (e.g. `Resources::StartDependenciesLoad()` beside `StartResourceLoad()`, each with its own finalize method).
- When work passes through several methods, tasks or threads, define the methods in the order they run, and list the stages in a short comment on the class or struct that implements them (e.g. `GpuGenericLoader::State`).
- Prefer keeping statements, function calls, declarations, and conditions on a single line, even when long. Do not enforce a fixed maximum line length.
- Separate logical sub-steps with a blank line — e.g. fill a descriptor / `…CreateInformation`, then a blank line before the `Create…` call that consumes it; keep a block of local declarations apart from the statement that uses them.
- When creating new files add the copyright notice used in the other files, with the current year.

### Control flow

- When a function handles alternative cases, write them as explicit branches (`if`/`else`), not as an early `return` from one case followed by the other case's code after the `if`. Early returns are for guards: rejecting invalid input or nothing to do, before the function's main work.

### Comments

- When writing new implementation comments do not narrate the rationale for an edit or reference what used to be there - that belongs in the commit message, not the source.
- Keep existing implementation comments. If copying or refactoring code, keep the comment if still relevant. This also applies to TODO comments.
- Write Doxygen API documentation on classes/methods/fields. Write smart and concise documentation that does not include implementation details, and also doesn't repeat what is obvious from method/class name or signature, but instead tells you how to use the API.
- Do not mention the caller/user of a method/class when writing documentation. Each method/class should be treated as a black box that may be potentially used for other purpose than the originally intended one.
- Don't document a method that overrides a documented one, not even with `@copydoc`. The only exception is a `@note` about behavior that a caller using the base type must know.
- Before finishing, check every sentence of the Doxygen comments you added or changed: would it still be true if the method were rewritten with the same contract? If not, it describes the implementation, so delete it. This applies even if a caller could observe it. Don't write a comment by going through the steps of the code or of the plan.
- Keep implementation comments to a minimum:
  - You can split up larger code blocks into meaningful sections using an implementation comment
  - You can comment on non-obvious constraints, workarounds for bugs or other things that might be missed without the comment
  - Otherwise use meaningful variable names so the code is self-documenting
  - A short trailing `//` may state a literal's or field's units/meaning (e.g. `outPixelFormat = PF_RG32U; // 64-bit block`, `B3D_UNIFORM_BUFFER_MEMBER(Vector2I, gSize)  // decoded output size in pixels`)

### Documentation examples

Pairs of comments that say the same thing: one written the way to avoid, one in the user's style. Write new comments like the good examples.

**Stream layout of a skin cache entry (implementation comment)**

Bad:

```cpp
// The deformed positions, normals and tangents come first, as streams of their own. The entry's draws also read the mesh's
// attributes other than the deformed ones and the blend data. A mesh stream that holds any of them keeps its offsets and
// strides, with the deformed attributes turned into padding, and follows. Mesh streams without any are left out. The previous
// positions come last, so draws that don't read them declare no stream for them.
```

Good:

```cpp
// Deformed positions, normals and tangents are placed in their own streams first. Source mesh streams containing non-deformable attributes come next.
// If such a stream also contains deformable attributes, they are masked out via VES_PADDING, so they are never accessed (they are replaced by their
// deformed versions). Finally, previous position stream comes last, as it's optional.
```

Why the good one is better:
- Each sentence starts with the thing it is about and says what happens to it, in the order the code does it.
- It uses the code's own terms (source mesh, non-deformable attributes, `VES_PADDING`) instead of paraphrasing them through negation ("attributes other than the deformed ones and the blend data").
- It explains the reason in a short clause ("so they are never accessed", "as it's optional") and leaves out details the code already shows (offsets and strides kept, unused streams skipped) and secondary consequences ("draws that don't read them declare no stream for them").

**Method that executes or queues work (Doxygen comment)**

Bad:

```cpp
/**
 * Applies @p mappings, which give memory to pages without memory, before returning if the device applies them immediately (see
 * GpuDevice::TryExecutePageMappingsImmediately()) and no queued mapping takes memory away, and queues them otherwise.
 */
```

Good:

```cpp
/**
 * Maps memory to unmapped pages. If the device supports immediate mapping (see GpuDevice::TryExecutePageMappingsImmediately()) and
 * every removal queued by QueueRemovals() has executed, the mappings execute before this method returns. Otherwise they are queued.
 */
```

Why the good one is better:
- The first sentence says what the method does. Each outcome gets its own sentence, with its condition in front of it, instead of one sentence where "before returning if ... and ..., and ... otherwise" leaves the reader to work out which clause each condition belongs to.
- It names things with a short term (unmapped pages, removal) instead of describing them in a roundabout way ("pages without memory", "a queued mapping that takes memory away").
- It points to the related method for a term it doesn't define, instead of re-explaining it inline.

**Override of a documented method (Doxygen comment)**

Bad:

```cpp
/**
 * @copydoc IStreamable::LoadStreamingData
 *
 * Blocks until the bytes of all sources are read. Converts the pixels to the texture's format if they are in another one, and writes
 * them as WriteData() does, which the returned operation doesn't wait for. Skips a source whose meta-data or size doesn't fit the
 * texture, with an error. The operation fails only if a source couldn't be read.
 */
TAsyncOp<Result> LoadStreamingData(TArrayView<const StreamingDataSource> sources, StreamingDataLoadFlags flags) override;
```

Good:

```cpp
TAsyncOp<Result> LoadStreamingData(TArrayView<const StreamingDataSource> sources, StreamingDataLoadFlags flags) override;
```

Why the good one is better:
- The base method documents the contract: what the method loads, and when the returned operation completes or fails.
- Each sentence of the bad one is a step of the implementation, in the order the code does them. A version that reads asynchronously or converts on the GPU would make them untrue, but changes nothing for the caller.

**Comments to imitate**

From `B3DGUIStyleSheet.h`. They are short, start with what the method returns or does, and describe results (the width that gets drawn), not steps:

```cpp
/**
 * Returns the width of the border as drawn, in physical pixels at the provided DPI scale, or zero if the border isn't
 * visible. Visible borders are snapped down to whole pixels but are always at least one pixel wide.
 */
float GetPhysicalWidth(float scale) const;

/** Drops the state flags that cannot apply together, so that mutually exclusive states resolve to a single, predictable look. */
static GUIElementStates NormalizeState(GUIElementStates state);

/**
 * Checks if the style sheet has a ruleset for this particular class.
 *
 * @param elementClass		Class name to check.
 * @param elementType		Optional name of the GUI element type. If not empty, only classes matching this element will be considered.
 * @return					True if there is at least one ruleset for the class.
 */
bool HasRulesetForClass(StringView elementClass, StringView elementType = "") const;
```

## Architectural Changes

Don't localize a change just to keep it small. If reshaping a higher-level system yields a cleaner API, expand the scope and redesign it rather than bolting the feature on. Clean means clear method names, no duplicated logic, and symmetric paired operations (`Begin`/`End`, `Acquire`/`Release`, `Create`/`Destroy`).

Design new mechanisms for the general case, not for the one use case at hand. When a feature needs a new hook, option or calculation, ask which other callers and types could need it, and shape the API for them:
- A flag that says what the caller does ("the caller serializes streaming data separately"), which any type can act on, rather than a field that names the one object it applies to.
- A calculation in the shared utility class (`PixelUtility`, `Math`), rather than inside the first class that needs it.
- An existing constant, type or helper with the same meaning (`kGpuPageSize`), rather than a new one.

This is about shape, not speculation: don't add parameters or extension points that nothing uses yet.

The framework is still in development, so a change may break backwards compatibility of the API and of saved data. Preserve it when that costs nothing, such as by giving a new RTTI field a new ID. Don't add API, conversions, fallbacks or other handling just to support old code or old data.

## Answering Questions and Planning

- Be succinct: give the answer directly, note important gotchas, optionally a short example. No restating context, no exhaustive option surveys.
- When producing an implementation plan, if a big/pivotal decision arises — one the rest of the plan hinges on (e.g. a core data-flow choice, an interface boundary, a correctness assumption that determines whether the whole approach works) — stop and ask before finishing the plan. Do not bake the decision in as an assumption and present a completed plan around it.

## Agent Workflow

- Always store plans on Promptling, on the feature, bug or task they belong to. If there is none, create one. Promptling is backed up, while local files are not. Keep the decisions, progress and next steps there up to date as well, so the work can be resumed without any local files.
- Memory holds only knowledge that outlives a single task: user preferences, recurring traps, environment facts, and design rationale not visible in the code. It doesn't hold plans or task progress. When a task finishes, reduce its notes to the lasting lessons or delete them.
- Do not create temporary files in the repository folder unless the location is already .gitignored. Put temporaries (scratch scripts, logs, working notes) in `../Temp/<session name>/`, relative to the main repository checkout.
- Put non-temporary outputs that should not be committed (reports, mockups, comparison results) in `../Artifacts/<session name>/`.
- Create git worktrees under `../Worktrees/`, relative to the main repository checkout (e.g. `../Worktrees/Framework/<name>` for Framework branches).

## Other notes

- Never modify or include in refactors code in `Dependencies` or `ThirdParty` folders.
- When performing refactors (simple renames or architectural changes) look up the modified types in the manuals under `Documentation/Manuals/docs` and update them.
