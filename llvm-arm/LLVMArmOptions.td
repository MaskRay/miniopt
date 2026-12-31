include "llvm/Option/LibraryOptions.td"

def LLVMArmOptions : OptionsStruct<"">;

defm output_file : ValueField<"o", "StringRef", "", "Write the module here">;
defm emit_text : BoolField<"S", "false", "Write text">;
defm : ListField<"passes", "StringRef", "instcombine, gvn, licm">;
defm : BoolField<"sample-rss", "false", "Sample RssAnon during the passes">;
defm : BoolField<"print-counts", "false", "Print what the passes did">;
