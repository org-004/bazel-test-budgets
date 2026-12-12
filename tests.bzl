"""Minimal executable test rule for the benchmark fixtures."""

def _impl(ctx):
    out = ctx.actions.declare_file(ctx.label.name)
    ctx.actions.symlink(output = out, target_file = ctx.file.src, is_executable = True)
    return [DefaultInfo(executable = out), RunEnvironmentInfo(environment = {"BENCH_THROTTLE": "1"} if ctx.attr.throttle else {})]

fixture_test = rule(
    implementation = _impl,
    test = True,
    attrs = {"throttle": attr.bool(), "src": attr.label(allow_single_file = True, default = ":fixture.py")},
)
