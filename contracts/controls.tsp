using TypeSpec.JsonSchema;
namespace Studio;

enum Owner {
  Auto: "auto", Timeline: "timeline", Replay: "replay", Desktop: "desktop",
  Controller: "controller", Unavailable: "unavailable"
}

enum EventType {
  Marker: "marker", Ownership: "ownership", Grab: "grab", Release: "release", Touch: "touch",
  Separate: "separate", Unknown: "unknown", Restored: "restored", Step: "step", Recover: "recover"
}

model Lease {
  @minValue(0) @maxValue(3600) at: float64;
  @minValue(0) @maxValue(3600) until: float64;
  owner: Owner;
}

// A sample can reach the independent writer later than its acquisition.
// Record inputs and their first eligible steps, never behavior outputs.
model RecordedControl {
  ...RuntimePose;
  targeted: boolean;
  owner: Owner;
  cancelled: boolean;
  @minValue(0) @maxValue(3600) at: float64;
  origin?: RuntimeStamp;
}

model RecordedPoll {
  tick: uint32;
  @minValue(0) @maxValue(3600) at: float64;
  desktop?: RecordedControl;
  right?: RecordedControl;
  left?: RecordedControl;
  desktopRelease?: boolean = false;
  controllerRelease?: boolean = false;
  cut?: boolean = false;
  lease?: RuntimeCounter;
  @minValue(0) @maxValue(3610) validUntil?: float64;
}

model InputTake {
  version: 1;
  @minValue(30) @maxValue(480) rate: float64;
  ticks: uint32;
  @minItems(1) @maxItems(65536) observations: RecordedPoll[];
}

model PulseAction {
  event: EventName;
  action: Action.pulse;
  @minValue(0) @maxValue(2) value: float32;
}
model CaptureAction {
  event: EventName;
  action: Action.capture;
  value: 1;
}
model StyleAction {
  event: EventName;
  action: Action.style;
  value: 0 | 1 | 2 | 3;
}
model ExposureAction {
  event: EventName;
  action: Action.exposure;
  @minValue(-4) @maxValue(4) value: float32;
}

union Reaction { PulseAction, CaptureAction, StyleAction, ExposureAction }
@maxItems(64) model Reactions is Array<Reaction>;
