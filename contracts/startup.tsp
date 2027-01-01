using TypeSpec.JsonSchema;
namespace Studio;

// A reader that only knows ContractVersion rejects the added required feature.
// Existing scenes and compute documents retain their original envelope.
model StartupContract {
  ...ContractVersion;
  startup: 1;
}

@minLength(1) @maxLength(64)
scalar PresetName extends string;

model ClockRequest {
  @extension("x-launch", #{field:"rate", option:"rate", fallback:120, unit:"Hz"})
  @minValue(30) @maxValue(480) physicsHz?: float32;
  @extension("x-launch", #{field:"fps", option:"fps", scope:"display", fallback:90, unit:"Hz"})
  @minValue(1) @maxValue(480) displayHz?: float64;
  @extension("x-launch", #{field:"seek", option:"time", scope:"display", fallback:0, unit:"s"})
  @minValue(0) @maxValue(3600) startSeconds?: float64;
  // A positive endpoint bounds image samples exclusively. Complete the
  // fixed world through that time even if the final display is earlier.
  @extension("x-launch", #{field:"endSeconds", option:"until", fallback:0, unit:"s"})
  @minValue(0) @maxValue(3600) endSeconds?: float64;
}

enum SimulationMode { Auto: "auto", Fixed: "fixed", Realtime: "realtime" }
model RuntimeSettings {
  clock?: ClockRequest;
  // Retain absence during the sparse merge. A selected preset may explicitly
  // restore automatic selection even when the base requests another mode.
  @extension("x-launch", #{fallback:"auto"})
  simulation?: SimulationMode;
}
model RuntimePreset {
  name: PresetName;
  settings: RuntimeSettings;
}
// Host-only. Window extents are requested logical pixels. The device and
// swapchain determine the actual drawable extent, format and presentation mode.
model HostWindow {
  @minLength(1) @maxLength(96) target: string;
  @minValue(64) @maxValue(8192) width: uint32;
  @minValue(64) @maxValue(8192) height: uint32;
  @minLength(1) @maxLength(160) title?: string;
  // An unavailable optional surface never holds the other endpoints.
  optional?: boolean = true;
  vsync?: boolean = true;
  visible?: boolean = true;
  input?: boolean = true;
}
model HostSurfaces {
  @maxItems(32) windows: HostWindow[];
  @minLength(1) @maxLength(96) projectionTarget?: string;
}

model RuntimePlan {
  base?: RuntimeSettings;
  defaultPreset?: PresetName;
  @minItems(1) @maxItems(64) presets?: RuntimePreset[];
}

// The host compiles these sparse values to an immutable launch receipt. No
// platform choice becomes part of a scene, graph, solver or per-frame state.
model LaunchExtent {
  @minValue(64) @maxValue(8192) width: uint32;
  @minValue(64) @maxValue(8192) height: uint32;
}
@minLength(1) @maxLength(32767)
scalar LaunchPath extends string;

model LaunchDevice {
  @extension("x-launch", #{option:"device", scope:"all", fallback:"auto"})
  @minValue(0) @maxValue(255) adapter?: uint32;
  @extension("x-launch", #{option:"api", scope:"all", fallback:14})
  api?: 13 | 14;
  @extension("x-launch", #{option:"validate", scope:"all"})
  validate?: boolean;
  @extension("x-launch", #{option:"headless", scope:"all"})
  headless?: boolean;
  @extension("x-launch", #{option:"window", scope:"display", fallback:"1440x850"})
  window?: LaunchExtent;
  @extension("x-launch", #{option:"xr", scope:"display"})
  xr?: boolean;
  @extension("x-launch", #{option:"no-vsync", scope:"display"})
  noVsync?: boolean;
}

model LaunchTasks {
  @extension("x-launch", #{option:"workers", fallback:"auto"})
  @minValue(0) @maxValue(32) workers?: uint32;
  @extension("x-launch", #{option:"parallel-frame"})
  parallelFrame?: boolean;
  @extension("x-launch", #{option:"pipeline-simulation"})
  pipelineSimulation?: boolean;
  @extension("x-launch", #{option:"prewarm"})
  prewarm?: boolean;
  @extension("x-launch", #{option:"prewarm-frames"})
  prewarmFrames?: boolean;
  @extension("x-launch", #{option:"foreground-assets"})
  foregroundAssets?: boolean;
  @extension("x-launch", #{option:"budget-us", scope:"renderer", fallback:"unlimited"})
  @minValue(1) @maxValue(10000000) budgetUs?: uint32;
}

model LaunchPlayback {
  @extension("x-launch", #{option:"preset"})
  preset?: PresetName;
  @extension("x-launch", #{option:"frames", scope:"all", fallback:"auto"})
  @minValue(1) @maxValue(10000000) frames?: uint32;
  @extension("x-launch", #{option:"warmup", scope:"all", fallback:0})
  @minValue(0) @maxValue(10000000) warmup?: uint32;
  @extension("x-launch", #{option:"loop", opposite:"no-loop", fallback:"auto"})
  loop?: boolean;
  @extension("x-launch", #{option:"prepare-loop"})
  prepareLoop?: boolean;
  @extension("x-launch", #{option:"paused"})
  paused?: boolean;
  @extension("x-launch", #{option:"watch", scope:"display"})
  watch?: boolean;
}

model LaunchScene {
  @extension("x-launch", #{option:"avatar"})
  avatar?: LaunchPath;
  @extension("x-launch", #{option:"spv"})
  shaders?: LaunchPath;
  @extension("x-launch", #{option:"size", fallback:"1280x720"})
  size?: LaunchExtent;
  @extension("x-launch", #{option:"shadow", fallback:2048})
  @minValue(256) @maxValue(8192) shadow?: uint32;
  @extension("x-launch", #{option:"samples", fallback:"auto"})
  samples?: 1 | 2 | 4 | 8;
  @extension("x-launch", #{option:"ipd", fallback:"auto"})
  @minValue(0) @maxValue(0.12) ipd?: float64;
  @extension("x-launch", #{option:"view", fallback:"left"})
  view?: RuntimeView;
  @extension("x-launch", #{option:"style", fallback:"natural"})
  style?: RuntimeStyle;
  @extension("x-launch", #{option:"host-state"})
  hostState?: boolean;
  @extension("x-launch", #{option:"interpolate-physics"})
  interpolatePhysics?: boolean;
  @extension("x-launch", #{option:"cpu"})
  cpu?: boolean;
  @extension("x-launch", #{option:"pad"})
  pad?: boolean;
  @extension("x-launch", #{option:"fluid"})
  fluid?: boolean;
  @extension("x-launch", #{option:"proxy"})
  proxy?: boolean;
}

model LaunchCapture {
  @extension("x-launch", #{option:"no-capture"})
  disabled?: boolean;
  @extension("x-launch", #{option:"capture"})
  folder?: LaunchPath;
  @extension("x-launch", #{option:"photo-every"})
  @minValue(1) @maxValue(10000000) photoEvery?: uint32;
  @extension("x-launch", #{option:"photo-hz"})
  @minValue(0.1) @maxValue(480) photoHz?: float64;
  @extension("x-launch", #{option:"photo-warmup", fallback:0})
  @minValue(0) @maxValue(10000000) photoWarmup?: uint32;
  @extension("x-launch", #{option:"disk-mib-s", fallback:0})
  @minValue(0) @maxValue(100000) diskMiBPerSecond?: float64;
  @extension("x-launch", #{option:"exact"})
  exact?: boolean;
  @extension("x-launch", #{option:"depth"})
  depth?: boolean;
  @extension("x-launch", #{option:"every", fallback:1})
  @minValue(1) @maxValue(10000000) every?: uint32;
  @extension("x-launch", #{option:"sequence"})
  sequence?: LaunchPath;
  @extension("x-launch", #{option:"shot"})
  shot?: LaunchPath;
  @extension("x-launch", #{option:"desktop-shot"})
  desktopShot?: LaunchPath;
  @extension("x-launch", #{option:"readback", scope:"gpu"})
  readback?: LaunchPath;
}

model LaunchInput {
  @extension("x-launch", #{option:"bindings", scope:"renderer"})
  bindings?: LaunchPath;
  @extension("x-launch", #{option:"ipc"})
  @minLength(1) @maxLength(64) ipc?: string;
  @extension("x-launch", #{option:"command-log"})
  commandLog?: LaunchPath;
  @extension("x-launch", #{option:"command-replay"})
  commandReplay?: LaunchPath;
}

model LaunchDiagnostics {
  @extension("x-launch", #{option:"profile", scope:"all"})
  profile?: boolean;
  @extension("x-launch", #{option:"metrics", scope:"all"})
  metrics?: LaunchPath;
  @extension("x-launch", #{option:"save-program"})
  saveProgram?: LaunchPath;
  @extension("x-launch", #{option:"events"})
  events?: LaunchPath;
  @extension("x-launch", #{option:"input-log"})
  inputLog?: LaunchPath;
  @extension("x-launch", #{option:"views"})
  views?: LaunchPath;
  @extension("x-launch", #{option:"probes"})
  probes?: LaunchPath;
  @extension("x-launch", #{option:"actors"})
  actors?: LaunchPath;
  @extension("x-launch", #{option:"palm-audit"})
  palmAudit?: LaunchPath;
  @extension("x-launch", #{option:"limb-audit"})
  limbAudit?: LaunchPath;
  @extension("x-launch", #{option:"mesh-audit"})
  meshAudit?: LaunchPath;
  @extension("x-launch", #{option:"solid-audit"})
  solidAudit?: LaunchPath;
  @extension("x-launch", #{option:"stage-audit"})
  stageAudit?: LaunchPath;
  @extension("x-launch", #{option:"finger-audit"})
  fingerAudit?: LaunchPath;
  @extension("x-launch", #{option:"digit-audit"})
  digitAudit?: LaunchPath;
  @extension("x-launch", #{option:"joints"})
  joints?: LaunchPath;
  @extension("x-launch", #{option:"bodies"})
  bodies?: LaunchPath;
}

// A source is either an explicit, strictly increasing sequence of display
// indices, or a periodic signal sampled at the display clock.
model LaunchEvent {
  @minLength(1) @maxLength(96) name: string;
  @minItems(1) @maxItems(4096) frames?: uint32[];
  @minValue(0.001) @maxValue(480) frequencyHz?: float64;
}
model LaunchEvents {
  @minItems(1) @maxItems(256) sources: LaunchEvent[];
}
model HostLaunch {
  device?: LaunchDevice;
  tasks?: LaunchTasks;
  clock?: ClockRequest;
  playback?: LaunchPlayback;
  scene?: LaunchScene;
  capture?: LaunchCapture;
  diagnostics?: LaunchDiagnostics;
  input?: LaunchInput;
  events?: LaunchEvents;
}
