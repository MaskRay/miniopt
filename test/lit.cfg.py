import lit.formats
import os

config.name = "miniopt"
config.test_format = lit.formats.ShTest()
config.suffixes = [".ll"]
config.test_source_root = os.path.dirname(__file__)
config.test_exec_root = lit_config.params["out"]
for k in ("ASAN_OPTIONS", "UBSAN_OPTIONS"):
    if k in os.environ:
        config.environment[k] = os.environ[k]
config.environment["PATH"] = os.pathsep.join(
    [lit_config.params["miniopt"], lit_config.params["llvm"], os.environ["PATH"]])
