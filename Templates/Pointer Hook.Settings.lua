return {
    SchemaVersion = 2,
    Id = "manifold.builtin.pointer-hook",
    Caption = "Pointer hook",
    Description = "Keeps the base address of the instruction in <Name>Ptr, for records such as [PlayerPtr]+108.",
    Category = "Manifold Engine",
    InSubMenu = false,
    Order = 6,
    Tags = { "injection", "aob", "pointer" },
    Requires = { "Module", "HookName", "AoBStr", "OriginalBytes", "OriginalOpcodes", "JumpType", "BaseAddressRegister" },
    Memory = {
        AskForInjectionAddress = true,
        AskForHookName = true,
        AppendToHookName = "Hook",
    },
}
