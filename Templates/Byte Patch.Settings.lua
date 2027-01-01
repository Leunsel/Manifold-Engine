return {
    SchemaVersion = 2,
    Id = "manifold.builtin.byte-patch",
    Caption = "Byte patch",
    Description = "Writes bytes over the instruction and puts the old ones back. Leave the bytes empty to replace the instruction with NOPs.",
    Category = "Manifold Engine",
    InSubMenu = false,
    Order = 8,
    Tags = { "patch", "bytes", "nop" },
    Requires = { "Module", "HookName", "AoBStr", "OriginalBytes", "SelectionSize" },
    Inputs = {
        { Name = "Bytes", Type = "string", Caption = "Bytes (empty: NOPs)", Default = "" },
    },
    Memory = {
        AskForInjectionAddress = true,
        AskForHookName = true,
        AppendToHookName = "Patch",
    },
}
