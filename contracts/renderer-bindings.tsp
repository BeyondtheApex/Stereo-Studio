using TypeSpec.JsonSchema;
namespace Studio;

// Player bindings are a host document. Neither RendererIR nor RuntimeIR
// depends on these application-level choices.
model RendererPort {
  @minLength(1) @maxLength(96) unit: string;
  @minLength(1) @maxLength(96) port: string;
}
model RendererTableSample {
  t: DriveSeconds;
  @minItems(1) @maxItems(4194304) words: uint32[];
}
model RendererTable {
  ...RendererPort;
  @minValue(4) @maxValue(16384) stride: uint32;
  @minItems(1) @maxItems(65536) samples: RendererTableSample[];
}
// One contiguous, headerless publication. A streaming port may start at a
// coarser level. Its file then contains every level from there to the end.
model RendererImageSample {
  t: DriveSeconds;
  file: LaunchPath;
  firstMip?: uint32;
}
model RendererImage {
  ...RendererPort;
  @minItems(1) @maxItems(65536) samples: RendererImageSample[];
  // Includes all simultaneous image allocations and upload staging.
  @minValue(1) budgetBytes?: uint32;
}
model RendererColumn {
  ...RendererPort;
  @minLength(1) @maxLength(64) column: string;
  @minLength(1) @maxLength(64) layout: string;
  @minValue(4) @maxValue(16384) stride: uint32;
  @minLength(1) @maxLength(96) countPort?: string;
}
model RendererRowEdit {
  @minValue(1) tick: uint32;
  @minLength(1) @maxLength(64) column: string;
  @minLength(1) @maxLength(64) space: string;
  @minLength(1) @maxLength(64) owner: string;
  // Omit the payload to remove an existing row.
  @minItems(1) @maxItems(4096) words?: uint32[];
}
model RendererRuntime {
  program: LaunchPath;
  // A dedicated solverFeedback consumer may use the Runtime without
  // separately publishing its ordinary user-authored columns.
  @maxItems(4096) columns: RendererColumn[];
  @maxItems(65536) edits?: RendererRowEdit[];
}
model RendererActor {
  // The first actor for a mesh names skeleton.asset. A later actor can
  // reference an earlier import while supplying its own motion channels.
  skeleton: SkeletonInput;
  @maxValue(255) instanceOf?: uint32;
  @minValue(0.1) @maxValue(10) height?: float32 = 1.72;
  feet?: Position;
  yaw?: Coordinate = 0;
}
model RendererCast {
  @minLength(1) @maxLength(96) unit: string;
  @minLength(1) @maxLength(96) prefix: string;
  @minValue(0.001) @maxValue(3600) duration: float64;
  @minItems(1) @maxItems(256) actors: RendererActor[];
}
model RendererHeadset {
  ...RendererPort;
  @minItems(1) @maxItems(2) order: uint32[];
}
model RendererSurface {
  ...RendererPort;
  @minValue(1) @maxValue(268435455) count: uint32;
}
model RendererReaction {
  @minLength(1) @maxLength(64) space: string;
  @minLength(1) @maxLength(64) owner: string;
  // $hand names the hand drive. Other names must name a world drive.
  body: BodyName;
}
model RendererFeedback {
  ...RendererPort;
  @minItems(1) @maxItems(4096) rows: RendererReaction[];
}
model RendererPhysics {
  ...RendererPort;
  @minValue(1) @maxValue(480) fixedHz: uint32;
  @minValue(0.001) @maxValue(3600) duration: float64;
  world: WorldInput;
  deformable?: RendererSurface;
  fluid?: RendererSurface;
  feedback?: RendererFeedback;
}
model RendererBindings {
  format: "studio-renderer-bindings";
  version: 1;
  @minItems(1) @maxItems(4096) tables?: RendererTable[];
  @minItems(1) @maxItems(4096) images?: RendererImage[];
  runtime?: RendererRuntime;
  @minItems(1) @maxItems(256) casts?: RendererCast[];
  @minItems(1) @maxItems(256) headset?: RendererHeadset[];
  physics?: RendererPhysics;
}
