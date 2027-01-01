// Exercise both contract extensions in the relocated default program.
import program from '../compute/presentation.js'
import {withRuntime} from '../../authoring/sdk.js'

export default withRuntime(program, {
    base: {simulation: 'fixed', clock: {physicsHz: 120, displayHz: 90}}
})
