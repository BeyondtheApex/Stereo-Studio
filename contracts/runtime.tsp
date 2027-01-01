import "@typespec/json-schema";
using TypeSpec.JsonSchema;
@jsonSchema
namespace Studio;

model RuntimeEntitySpec {
  @minLength(1) @maxLength(64) @pattern("^[a-zA-Z0-9_.-]+$") space: string;
  @minLength(1) @maxLength(64) @pattern("^[a-zA-Z0-9_.-]+$") name: string;
}

// Columns attach application-defined rows to entity indices. No program,
// graphics layout, device or vendor module is needed to load a column.
model RuntimeColumn {
  @minLength(1) @maxLength(64) name: string;
  @minLength(1) @maxLength(64) layout: string;
  @minValue(4) @maxValue(16384) stride: uint32;
  @minValue(1) @maxValue(1048576) capacity: uint32;
  @maxItems(65536) owners: uint32[];
  @maxItems(4194304) words: uint32[];
}

// Modules are host-resolved aliases. No path, live state or device handles.
model RuntimeIR {
  format: "studio-runtime";
  version: 1;
  @minValue(1) @maxValue(480) fixedHz: uint32;
  @maxItems(65536) entities: RuntimeEntitySpec[];
  @maxItems(256) modules: string[];
  @maxItems(4096) columns?: RuntimeColumn[];
  @maxItems(4096) events: string[];
}
