import "@typespec/json-schema";
using TypeSpec.JsonSchema;
@jsonSchema
namespace Studio;

// One plan can be instantiated on several devices. Logical resource and
// argument indices never identify physical allocations or submitted frames.
enum RenderFormat {
  Buffer: "buffer", R8G8B8A8: "rgba8-unorm", SRGB8: "rgba8-srgb", RGBA16F: "rgba16-float",
  RGBA32F: "rgba32-float", R32U: "r32-uint", Depth32: "depth32-float",
  R8: "r8-unorm", RG8: "rg8-unorm", R16F: "r16-float", RG16F: "rg16-float", R32F: "r32-float",
  R11G11B10F: "r11g11b10-float", BC5: "bc5-unorm", BC5S: "bc5-snorm",
  BC6H: "bc6h-ufloat", BC6HS: "bc6h-sfloat", BC7: "bc7-unorm", BC7SRGB: "bc7-srgb"
}
enum RenderSemantic { Data: "data", Linear: "linear", Display: "display", Depth: "depth" }
enum RenderAccess { Read: "read", Write: "write", Update: "update", Sample: "sample", Sampler: "sampler", Uniform: "uniform", Query: "query" }
enum RenderStage {
  Vertex: "vertex", Fragment: "fragment", Compute: "compute",
  Generation: "raygeneration", Miss: "miss", ClosestHit: "closesthit",
  AnyHit: "anyhit", Intersection: "intersection", Callable: "callable",
  Task: "task", Mesh: "mesh"
}
enum RenderOp {
  Graphics: "graphics", Compute: "compute", Copy: "copy",
  Build: "build", Acquire: "acquire", Trace: "trace", External: "external"
}
enum RenderBuildMode { Fixed: "fixed", Rebuild: "rebuild", Update: "update" }
enum RenderGeometry { Triangles: "triangles", Aabbs: "aabbs" }
enum RenderCull { None: "none", Front: "front", Back: "back" }
enum RenderBlend { Opaque: "opaque", Alpha: "alpha", Add: "add" }
enum RenderLoad { Clear: "clear", Load: "load", Discard: "discard" }
enum RenderCompare { Less: "less", LessEqual: "less-equal", Equal: "equal", Greater: "greater", GreaterEqual: "greater-equal", Always: "always" }
enum RenderTopology { Triangles: "triangles", Lines: "lines", Points: "points" }
enum RenderSampler {
  NearestClamp: "nearest-clamp", LinearClamp: "linear-clamp",
  TrilinearRepeat: "trilinear-repeat", ShadowLE: "linear-less-equal"
}
enum RenderFilter { Nearest: "nearest", Linear: "linear" }
enum RenderAddress { Clamp: "clamp", Repeat: "repeat", Mirror: "mirror", Border: "border" }
model RenderSampling {
  min?: RenderFilter;
  mag?: RenderFilter;
  mip?: RenderFilter;
  u?: RenderAddress;
  v?: RenderAddress;
  w?: RenderAddress;
  @minValue(0) minLod?: float32;
  @minValue(0) maxLod?: float32;
  bias?: float32;
  compare?: RenderCompare;
  @minValue(1) anisotropy?: float32;
}
model RenderResource {
  @minLength(1) @maxLength(96) name: string;
  format: RenderFormat;
  semantic: RenderSemantic;
  @minValue(1) width: uint32;
  @minValue(1) height: uint32;
  @minValue(1) layers: uint32;
  @minValue(1) mips: uint32;
  @minValue(1) samples: uint32;
  external: boolean;
  // Tightly packed mip zero in layer order, little endian words. Only a
  // final short word may be zero-padded. Padding is never uploaded.
  @minItems(1) @maxItems(4194304) initial?: uint32[];
  // Presence of depth, including one, declares a 3D image with one array layer.
  @minValue(1) depth?: uint32;
  // Square 2D image with aligned groups of six faces in Vulkan cube order.
  cube?: boolean;
  // An external sampler can use a resident suffix of the mip chain.
  // Shader LOD zero names the largest resident level.
  streamMips?: boolean;
}
model RenderSlice {
  index: uint32;
  mip: uint32;
  first: uint32;
  @minValue(1) count: uint32;
  // Only for sampled images. A single attachment, copy or storage use
  // addresses one level. A borrowed image defaults to its full mip chain.
  @minValue(1) levels?: uint32;
}
// A runtime sampled-image array has an initialized prefix (views). A
// variable count selects a smaller allocation within the layout capacity.
model RenderTextureTable {
  @minValue(1) @maxValue(4096) capacity: uint32;
  @minValue(1) @maxValue(4096) variable?: uint32;
  partial?: boolean;
  updateAfterBind?: boolean;
}
model RenderArgument {
  @minLength(1) @maxLength(96) name: string;
  binding: uint32;
  access: RenderAccess;
  sampler?: RenderSampler;
  view?: RenderSlice;
  // A table of sampled image descriptors. Each element has its own
  // resource range and lifetime, including independently leased images.
  @minItems(1) @maxItems(4096) views?: RenderSlice[];
  // Omit for fixed arrays. Their exact count is reflected from SPIR-V.
  table?: RenderTextureTable;
  // Index of a preceding acceleration structure build or import.
  acceleration?: uint32;
  sampling?: RenderSampling;
}
model RenderShader {
  stage: RenderStage;
  @minLength(1) @maxLength(128) entry: string;
  @minLength(64) @maxLength(64) @pattern("^[a-f0-9]+$") module: string;
  @maxItems(64) args: RenderArgument[];
  @maxItems(32) constants: uint32[];
}
model RenderColor {
  view: RenderSlice;
  // Float color averages samples. An integer ID selects sample zero.
  resolve?: RenderSlice;
  load: RenderLoad;
  store: boolean;
  @minItems(4) @maxItems(4) clear: float32[];
  blend: RenderBlend;
}
model RenderDepthBias {
  constant: float32;
  slope: float32;
}
enum RenderDepthResolve { First: "first", Min: "min", Max: "max", MinOrFirst: "min-or-first" }
model RenderDepth {
  view: RenderSlice;
  resolve?: RenderSlice;
  resolveMode?: RenderDepthResolve;
  bias?: RenderDepthBias;
  load: RenderLoad;
  store: boolean;
  compare: RenderCompare;
  @minValue(0) @maxValue(1) clear: float32;
  write: boolean;
}
model RenderRect {
  x: uint32;
  y: uint32;
  @minValue(1) width: uint32;
  @minValue(1) height: uint32;
}
enum RenderComponent { Float: "float32", Int: "int32", Uint: "uint32" }
model RenderAttribute {
  @maxValue(31) location: uint32;
  offset: uint32;
  `scalar`: RenderComponent;
  @minValue(1) @maxValue(4) lanes: uint32;
}
model RenderStream {
  view: RenderSlice;
  @minValue(4) stride: uint32;
  @minItems(1) @maxItems(32) attributes: RenderAttribute[];
}
model RenderMeshDispatch {
  task?: RenderShader;
  shader: RenderShader;
  @minItems(3) @maxItems(3) groups: uint32[];
}
model RenderDraw {
  `op`: RenderOp.Graphics;
  @minLength(1) @maxLength(96) name: string;
  vertex?: RenderShader;
  mesh?: RenderMeshDispatch;
  stream?: RenderStream;
  fragment: RenderShader;
  @maxItems(8) colors: RenderColor[];
  depth?: RenderDepth;
  topology: RenderTopology;
  cull: RenderCull;
  mask: uint32;
  viewport?: RenderRect;
  firstInstance: uint32;
  firstVertex: uint32;
  vertexOffset: int32;
  vertices: uint32;
  instances: uint32;
  indices?: RenderSlice;
  indirect?: RenderSlice;
  @minValue(1) drawCount?: uint32;
}
model RenderDispatch {
  `op`: RenderOp.Compute;
  @minLength(1) @maxLength(96) name: string;
  kernel: RenderShader;
  @minItems(3) @maxItems(3) groups: uint32[];
  indirect?: RenderSlice;
}
model RenderCopy {
  `op`: RenderOp.Copy;
  @minLength(1) @maxLength(96) name: string;
  source: RenderSlice;
  target: RenderSlice;
}
model RenderInstance {
  @maxValue(16777215) id: uint32;
  @maxValue(255) mask: uint32;
  mesh: uint32;
  @maxValue(63) record?: uint32 = 0;
  @minItems(12) @maxItems(12) transform: float32[];
}
model RenderMesh {
  kind: RenderGeometry;
  stream: RenderSlice;
  @minValue(1) count: uint32;
  @minValue(12) stride: uint32;
  indices?: RenderSlice;
  opaque?: boolean = true;
}
model RenderBuildBudget {
  @minValue(1) primitives?: uint32;
  @minValue(1) storageBytes?: uint32;
  @minValue(1) scratchBytes?: uint32;
  /** Per slot. Limit consecutive topology-preserving updates between full builds. */
  @minValue(1) updates?: uint32;
}
model RenderBuild {
  `op`: RenderOp.Build;
  @minLength(1) @maxLength(96) name: string;
  mode: RenderBuildMode;
  @minItems(1) @maxItems(4096) meshes: RenderMesh[];
  @minItems(1) @maxItems(65536) instances: RenderInstance[];
  budget?: RenderBuildBudget;
}
model RenderAcquire {
  `op`: RenderOp.Acquire;
  @minLength(1) @maxLength(96) name: string;
}
model RenderHitGroup {
  closest: RenderShader;
  any?: RenderShader;
  intersection?: RenderShader;
}
model RenderTraceBudget {
  @minValue(1) payloadBytes?: uint32;
  @minValue(1) callableBytes?: uint32;
  @minValue(1) attributeBytes?: uint32;
  @minValue(1) stackBytes?: uint32;
  @minValue(1) tableBytes?: uint32;
}
model RenderTrace {
  `op`: RenderOp.Trace;
  @minLength(1) @maxLength(96) name: string;
  generation: RenderShader;
  @minItems(1) @maxItems(64) misses: RenderShader[];
  @minItems(1) @maxItems(64) hits: RenderHitGroup[];
  @maxItems(64) callables: RenderShader[];
  budget?: RenderTraceBudget;
  @minValue(1) recursion: uint32;
  @minItems(3) @maxItems(3) extent: uint32[];
  indirect?: RenderSlice;
}
// A package contract is relocatable. Only a manifest path and its public
// interface enter the plan, never a DLL, implementation digest or pointer.
enum RenderPassMode { Independent: "independent", Single: "single", Batch: "batch" }
model RenderPassViews {
  mode: RenderPassMode;
  @minValue(1) @maxValue(32) maxBatch: uint32;
  history: boolean;
}
enum RenderExecution { Recorded: "host", Submitted: "external" }
model RenderExtension {
  @minLength(1) @maxLength(64) name: string;
  @minLength(1) @maxLength(1024) manifest: string;
  @minValue(1) contract: uint32;
  @minValue(1) configVersion: uint32;
  views: RenderPassViews;
  // Missing in existing renderer IR. Defaults to a borrowed command buffer.
  execution?: RenderExecution;
}
model RenderPassPort {
  @minLength(1) @maxLength(96) name: string;
  access: RenderAccess;
  view: RenderSlice;
  rect?: RenderRect;
}
model RenderPassBinding {
  // A view-independent node has one binding and no invented view identity.
  @minLength(1) @maxLength(96) id?: string;
  @minItems(1) @maxItems(64) ports: RenderPassPort[];
}
model RenderExternal {
  `op`: RenderOp.External;
  @minLength(1) @maxLength(96) name: string;
  @minLength(1) @maxLength(96) instance: string;
  extension: RenderExtension;
  @maxItems(4096) config: uint32[];
  // Maximum across all instances and their active slots for this step.
  @minValue(1) budgetBytes?: uint32;
  @minItems(1) @maxItems(64) bindings: RenderPassBinding[];
  @minValue(1) @maxValue(32) batchWidth: uint32;
}
union RenderStep { RenderDraw, RenderDispatch, RenderCopy, RenderBuild, RenderAcquire, RenderTrace, RenderExternal }
model RenderOutput {
  @minLength(1) @maxLength(96) name: string;
  view: RenderSlice;
  readback: boolean;
}
// Per-plan opt-ins. The host chooses when and where to export a snapshot.
model RenderDiagnostics {
  labels: boolean;
  graph: boolean;
  timing: boolean;
  resources: boolean;
}
model RendererIR {
  format: "studio-renderer";
  version: 2;
  @minItems(1) @maxItems(65536) resources: RenderResource[];
  @minItems(1) @maxItems(8192) steps: RenderStep[];
  @minItems(1) @maxItems(256) outputs: RenderOutput[];
  diagnostics?: RenderDiagnostics;
}

// RenderSession packages independent RendererIR programs using their same
// shader store. A public host maps only inputs left unconnected by the graph.
enum RenderTrigger { Display: "display", Fixed: "fixed", Event: "event", Progressive: "progressive" }
enum RenderSelection { Current: "current", Latest: "latest", Previous: "previous", Exact: "exact" }
model RenderLink {
  @minLength(1) @maxLength(96) input: string;
  @minLength(1) @maxLength(96) producer: string;
  @minLength(1) @maxLength(96) output: string;
  selection: RenderSelection;
  @minValue(1) maxAgeUs?: uint32;
  // An unbound initial sample is an error, never an implicit black image.
  @minLength(1) @maxLength(96) initial?: string;
}
model RenderUnit {
  @minLength(1) @maxLength(96) name: string;
  graph: RendererIR;
  trigger: RenderTrigger;
  @minValue(0.001) @maxValue(100000) frequencyHz?: float64;
  @minLength(1) @maxLength(96) event?: string;
  @minValue(1) @maxValue(65536) iterations?: uint32;
  @minValue(1) budgetUs?: uint32;
  // Keep intermediate iterations on device. Applies only to progressive units.
  finalReadback?: boolean;
  @minValue(2) @maxValue(64) slots: uint32;
  @maxItems(1024) links: RenderLink[];
}
model RenderSession {
  format: "studio-render-session";
  version: 2;
  @minItems(1) @maxItems(128) pipelines: RenderUnit[];
}
