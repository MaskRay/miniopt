include "llvm/Option/LibraryOptions.td"

def LLVMBenchOptions : OptionsStruct<"">;

defm output_file : ValueField<"o", "StringRef", "", "Write bitcode here">;
defm : ValueField<"pipeline", "StringRef", "", "Pass pipeline, or @file">;
defm : BoolField<"sample-rss", "false", "Report the peak RssAnon; not timed">;
