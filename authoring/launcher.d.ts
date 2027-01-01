import type {ComputeDocument,StudioIR,HostSurfaces,HostWindow,Launch} from './sdk.js'

/** Cold host decisions. No callback or script crosses the native boundary. */
export interface Project {
    readonly program: StudioIR | ComputeDocument | `${string}.ir.json`
    /** Bind declared targets to host surfaces before native initialization.
     * An explicit empty windows list runs without a desktop. */
    readonly surfaces?: Readonly<Omit<HostSurfaces,'windows'>> & {readonly windows: readonly HostWindow[]}
    /** Relative to project.ts. Registration order is significant. */
    readonly modules?: readonly string[]
    /** Select only on physical demand. A project DLL implements studio_solver_v1
     * and must be distinct from the native world-task modules. */
    readonly solver?: 'none' | 'physx' | {readonly module: string}
    /** Sparse, typed requests. CLI overrides are applied by the launcher. */
    readonly launch?: Launch
}
