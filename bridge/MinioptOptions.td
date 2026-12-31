include "llvm/Option/LibraryOptions.td"

def MinioptOptions : OptionsStruct<"">;

defm output_file : ValueField<"o", "StringRef", "", "Write the module here">;
defm emit_text : BoolField<"S", "false", "Write text">;
defm : ListField<"passes", "StringRef", "Passes, run on each function, or 'default'">;
defm num_threads : ValueField<"threads", "unsigned", "1", "Work on N functions at a time">;

defm : BoolField<"verify", "false", "Verify each function after each pass">;
defm : ValueField<"bisect-limit", "unsigned", "~0u", "Run only the first N pairs of pass and function">;
defm : BoolField<"print-bisect", "false", "Print the number of each pass and function">;

defm : BoolField<"print", "false", "Print each function">;
defm : BoolField<"print-counts", "false", "Print what the passes did">;
defm : BoolField<"print-stats", "false", "Print the time and memory of each stage as JSON">;
defm : BoolField<"sample-rss", "false", "Sample RssAnon during the passes">;
