// This namespace is private to the renderer. It is not a JSON wire type.
// The array counts describe ONE physical batch in this ABI, not the number
// of logical views in a pipeline, a world or an output.
namespace StudioGpu;

model Package { version: 4; oldest: 3; }
const BatchWidth = 2;

@minItems(4) @maxItems(4) model Float4 is Array<float32>;
@minItems(4) @maxItems(4) model Uint4 is Array<uint32>;
@minItems(4) @maxItems(4) model Matrix4 is Array<Float4>;

model SurfaceVertex {
  position: Float4;
  normal: Float4;
  tangent: Float4;
  uv: Float4;
}

model PointLamp {
  position: Float4;
  energy: Float4;
}

model SceneData {
  @minItems(BatchWidth) @maxItems(BatchWidth) eyeVP: Matrix4[];
  lightVP: Matrix4;
  @minItems(BatchWidth) @maxItems(BatchWidth) eyes: Float4[];
  /** Direction and intensity. */ key: Float4;
  /** Key color and environment intensity. */ keyRGB: Float4;
  /** Sky color and rim. */ sky: Float4;
  /** Skin, roughness, shadow radius and enable. */ control: Float4;
  /** Center and radius. */ prop: Float4;
  hand: Float4;
  /** Prop color and hand proxy flag. */ paint: Float4;
  /** Exposure, contrast, saturation and warmth. */ look: Float4;
  /** Vignette, glow, grain and time. */ film: Float4;
  /** Focus, aperture, near and far. */ lens: Float4;
  /** Width, height, history mix and custom strength. */ info: Float4;
  /** Vertex count, GPU pose, style and stage count. */ flags: Uint4;
  @minItems(2) @maxItems(2) operations: Uint4[];
  /** Particle radius, pad grid xy and particle count. */ simulation: Float4;
  /** Reservoir xz, deck height and reservoir visibility. */ apparatus: Float4;
  /** Local lights, pose slots, expression weights and skin flags. */ count: Uint4;
  @minItems(8) @maxItems(8) lamps: PointLamp[];
  @minItems(16) @maxItems(16) userValues: Float4[];
}

// Stages read prefixes of one uniform buffer. These two records extend
// the base block without duplicating fields in either target language.
model FilterScene extends SceneData {
  @minItems(BatchWidth) @maxItems(BatchWidth) inverseVP: Matrix4[];
}
model ExtendedScene extends FilterScene {
  lightParents: Uint4;
}

model Params {
  base: Float4 = #[1,1,1,1];
  /** Roughness, metallic, normal scale and alpha test. */
  surface: Float4 = #[1,0,1,0];
  /** Mesh kind, display mode, swapchain sRGB and material flags. */
  flags: Uint4;
}
