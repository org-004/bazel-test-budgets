"""Expose the standalone Linux observer as an executable for --run_under."""

def _observer_impl(ctx):
    executable = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(output = executable, target_file = ctx.file.src, is_executable = True)
    return [DefaultInfo(executable = executable)]

observer = rule(
    implementation = _observer_impl,
    executable = True,
    attrs = {"src": attr.label(allow_single_file = True, mandatory = True)},
)
