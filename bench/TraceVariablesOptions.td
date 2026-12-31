include "llvm/Option/LibraryOptions.td"

def TraceVariablesOptions : OptionsStruct<"">;

defm output_file : ValueField<"o", "StringRef", "", "Write the module here">;
defm add_syncs : BoolField<"sync", "false", "Add the calls of trace_sync">;
