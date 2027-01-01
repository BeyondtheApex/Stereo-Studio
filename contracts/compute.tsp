using TypeSpec.JsonSchema;
namespace Studio;

// The program carries logical resources and ranges. Native handles, descriptor
// sets, queues and allocation sizes belong to the device plan only.
enum BufferKind {
  Structured: "structured", Bytes: "bytes", Vertex: "vertex", Index: "index",
  Dispatch: "dispatch", Draw: "draw", DrawIndexed: "drawIndexed", Count: "count",
}
enum BufferLife {
  Transient: "transient", Slot: "slot", Static: "static", History: "history",
  Persistent: "persistent", External: "external",
}
enum BufferScalar { UInt: "uint", Int: "int", Float: "float" }
enum BufferAccess { Read: "read", Write: "write", Update: "update" }
enum ComputeOp {
  Kernel: "kernel", Fill: "fill", Copy: "copy",
  ClearImage: "clearImage", TransferImage: "transferImage", Visibility: "visibility",
}
enum GridMode { Elements: "elements", Groups: "groups", Indirect: "indirect" }

model BufferField {
  @minLength(1) @maxLength(96) name: string;
  `scalar`: BufferScalar;
  lanes: 1 | 2 | 4;
  offset: uint32;
}
// Initial data has one logical representation. The package writer can
// store large word arrays next to shader modules, addressed by digest.
const maxInitialWords = 4194304;
model WordFile {
  @minLength(64) @maxLength(64) sha256: string;
  @minValue(1) @maxValue(maxInitialWords) wordCount: uint32;
}
model InitialData {
  @minItems(1) @maxItems(maxInitialWords) words?: uint32[];
  blob?: WordFile;
}
model BufferSpec {
  @minLength(1) @maxLength(96) name: string;
  kind: BufferKind;
  life: BufferLife;
  @minItems(1) @maxItems(64) fields: BufferField[];
  @minValue(4) stride: uint32;
  @minValue(1) capacity: uint32;
  length: uint32;
  // Exact bits, including padding. Omission does not mean clear to zero.
  ...InitialData;
}
model BufferRegion {
  @minLength(1) @maxLength(96) resource: string;
  offset: uint32;
  @minValue(4) bytes: uint32;
}
// The enum identifiers match SPIR-V's ImageFormat names. The canonical
// value also determines VkFormat, the Slang element type and image_format.
enum TexelFormat {
  R32ui: "r32-uint", R32i: "r32-sint", R32f: "r32-float",
  Rgba8: "rgba8-unorm", Rgba16f: "rgba16-float", Rgba32f: "rgba32-float",
}
enum TexelColor { Data: "data", Linear: "linear-srgb" }
model TextureSpec {
  @minLength(1) @maxLength(96) name: string;
  format: TexelFormat;
  color: TexelColor;
  @minValue(1) width: uint32;
  @minValue(1) height: uint32;
  @minValue(1) layers: uint32;
  @minValue(1) mips: uint32;
  samples: 1 | 2 | 4 | 8 | 16 | 32 | 64;
  life: BufferLife;
  // Exact raw words for all layers of mip 0 in row-major order.
  ...InitialData;
}
// A descriptor spans one mip. The first selected layer becomes shader layer 0.
model TextureView {
  @minLength(1) @maxLength(96) resource: string;
  mip: uint32;
  firstLayer: uint32;
  @minValue(1) layers: uint32;
}
model TextureRegion {
  view: TextureView;
  pixels?: PixelRegion;
}
model TextureClear {
  `op`: ComputeOp.ClearImage;
  @minLength(1) @maxLength(96) name: string;
  @maxItems(256) after?: string[];
  target: TextureView;
}
enum ImageTransfer { Copy: "copy", Nearest: "nearest", Linear: "linear", Resolve: "resolve" }
model TextureTransfer {
  `op`: ComputeOp.TransferImage;
  @minLength(1) @maxLength(96) name: string;
  @maxItems(256) after?: string[];
  mode: ImageTransfer;
  source: TextureRegion;
  target: TextureRegion;
}
// Select the prepared camera by stable names. Physical batch and lane stay
// private to the renderer and may change when the output plan is replaced.
model ViewPort {
  @minLength(1) @maxLength(96) pipeline: string;
  @minLength(1) @maxLength(96) view: string;
}
// A source is a semantic name resolved at installation. Format is a
// versioned record ABI, never a Vulkan address or allocation size.
model SourceIdentity {
  @minLength(1) @maxLength(96) source: string;
  @minLength(1) @maxLength(96) format: string;
}
// A program using a presentation transform must be rejected by an older
// reader. It may also carry a separately negotiated startup request.
model PresentationContract {
  ...ContractVersion;
  presentation: 1;
  startup?: 1;
}
model TemporalStream {
  ...SourceIdentity;
  @minLength(1) @maxLength(64) name: string;
  // Extra logical records inside the header before the packed rows.
  @maxValue(65535) headerRecords?: uint32;
}
model TemporalKernel {
  @minLength(1) @maxLength(96) name: string;
  @minLength(1) @maxLength(96) entry: string;
  @minLength(64) @maxLength(64) module: string;
  @minValue(1) @maxValue(1024) threads: uint32;
  @minItems(1) @maxItems(16) streams: TemporalStream[];
  @minItems(1) @maxItems(30) params?: uint32[];
}
model PresentationPlan {
  // Omission explicitly consumes the latest usable source unchanged.
  transform?: TemporalKernel;
}
model StandardSources {
  @extension("x-publication", #{format:"skin.mat4x4f.v1"})
  skinPalette: "animation.palette";
  @extension("x-publication", #{format:"skin.weight.f32.v1"})
  morphWeights: "animation.morphs";
  @extension("x-publication", #{format:"pose.transform.v1"})
  rigid: "physics.rigid";
  @extension("x-publication", #{format:"position.inverseMass.v1"})
  deformable: "physics.deformable";
  @extension("x-publication", #{format:"position.inverseMass.v1"})
  fluid: "physics.fluid";
}
// Optional exact byte stride for externally published records. Format
// alone is not an array bounds check for authored ByteAddressBuffer loads.
model PublicationPort {
  ...SourceIdentity;
  @minValue(4) stride?: uint32;
}
model StoragePort {
  @minLength(1) @maxLength(96) name: string;
  access: BufferAccess;
  region?: BufferRegion;
  image?: TextureView;
  @extension("x-added-after", #{major:1, minor:0})
  publication?: PublicationPort;
  @extension("x-added-after", #{major:1, minor:0})
  view?: ViewPort;
}
model GridSize {
  x: uint32;
  y: uint32;
  z: uint32;
}
model ElementGrid {
  mode: GridMode.Elements;
  count: uint32;
}
model DirectGrid {
  mode: GridMode.Groups;
  groups: GridSize;
}
model IndirectGrid {
  mode: GridMode.Indirect;
  args: BufferRegion;
  // Dedicated 16 bytes. The final word records application-limit overflow.
  @minLength(1) @maxLength(96) checked: string;
  maxGroups: GridSize;
}
union ComputeGrid { ElementGrid, DirectGrid, IndirectGrid }

model ComputeKernel {
  `op`: ComputeOp.Kernel;
  @minLength(1) @maxLength(96) name: string;
  @maxItems(256) after?: string[];
  @minLength(1) @maxLength(96) entry: string;
  @minLength(64) @maxLength(64) module: string;
  threads: GridSize;
  grid: ComputeGrid;
  @minItems(1) @maxItems(64) ports: StoragePort[];
  // Additional uint32 push words. Element grids reserve word 0 for count.
  @minItems(1) @maxItems(32) params?: uint32[];
}
model BufferFill {
  `op`: ComputeOp.Fill;
  @minLength(1) @maxLength(96) name: string;
  @maxItems(256) after?: string[];
  target: BufferRegion;
  value: uint32;
}
model BufferCopy {
  `op`: ComputeOp.Copy;
  @minLength(1) @maxLength(96) name: string;
  @maxItems(256) after?: string[];
  source: BufferRegion;
  target: BufferRegion;
}
// Six inward-facing float4 planes per view. The visible uint2 records
// contain the original index and an eye mask, in stable source order.
model SphereVisibility {
  `op`: ComputeOp.Visibility;
  @minLength(1) @maxLength(96) name: string;
  @maxItems(256) after?: string[];
  spheres: BufferRegion;
  planes: BufferRegion;
  masks: BufferRegion;
  blocks: BufferRegion;
  visible: BufferRegion;
  command: BufferRegion;
  status: BufferRegion;
  count: uint32;
  @minValue(1) vertices: uint32;
  firstVertex: uint32;
  @minValue(0) radius?: float32;
}
union ComputeStep { ComputeKernel, BufferFill, BufferCopy, TextureClear, TextureTransfer, SphereVisibility }
model ComputeOutput {
  @minLength(1) @maxLength(96) name: string;
  source?: BufferRegion;
  image?: TextureRegion;
}
// The scene pass consumes a vertex stream directly or through a GPU-authored
// draw command. Indices are uint32 relative to the bound vertex view.
model DrawCount {
  source: BufferRegion;
  @minLength(1) @maxLength(96) checked: string;
}
model DrawBatch {
  @minValue(1) maximum: uint32;
  @minValue(16) stride: uint32;
  count?: DrawCount;
}
model DrawArguments {
  source: BufferRegion;
  @minLength(1) @maxLength(96) checked: string;
  batch?: DrawBatch;
}
model SurfaceDraw {
  @minLength(1) @maxLength(96) name: string;
  vertices: BufferRegion;
  indices?: BufferRegion;
  indirect?: DrawArguments;
}
// Optional rig anchors refer to glTF skin slots, never node traversal
// order. A hot-reloaded actor with a different slot identity is rejected.
model PaletteAnchor {
  index: uint32;
  @minLength(1) @maxLength(512) name: string;
  @minItems(3) @maxItems(3) pivot: float32[];
}
model PaletteActor {
  @minLength(1) @maxLength(64) actor: string;
  @minValue(1) joints: uint32;
  @minItems(1) @maxItems(65536) anchors?: PaletteAnchor[];
}
// The complete packed skin matrix array, in cast order. A single elements
// writer produces all columns in the slot before Skin reads this range.
model PaletteOutput {
  source: BufferRegion;
  @minItems(1) @maxItems(4096) actors: PaletteActor[];
}
model ComputePlan {
  version: 1;
  @maxItems(4096) buffers: BufferSpec[];
  @maxItems(4096) images?: TextureSpec[];
  @minItems(1) @maxItems(4096) steps: ComputeStep[];
  @maxItems(256) readbacks?: ComputeOutput[];
  @maxItems(4096) draws?: SurfaceDraw[];
  @extension("x-added-after", #{major:1, minor:0})
  palette?: PaletteOutput;
}
model ComputeDocument {
  format: "studio-compute";
  version: 1;
  contract: ContractVersion;
  compute: ComputePlan;
}
