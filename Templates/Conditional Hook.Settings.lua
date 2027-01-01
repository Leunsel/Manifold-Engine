return {
    SchemaVersion = 2,
    Id = "manifold.builtin.conditional-hook",
    Caption = "Conditional hook",
    Description = "Runs the case that the byte <Name>Flag picks: 0 is off, a number without a case switches back to 0.",
    Category = "Manifold Engine",
    InSubMenu = false,
    Order = 7,
    Tags = { "injection", "aob", "pointer", "flag" },
    Requires = { "Module", "HookName", "AoBStr", "OriginalBytes", "OriginalOpcodes", "JumpType", "BaseAddressRegister" },
    Inputs = {
        { Name = "Cases", Type = "integer", Caption = "Cases", Default = 2, Min = 1, Max = 16 },
    },
    Memory = {
        AskForInjectionAddress = true,
        AskForHookName = true,
        AppendToHookName = "Hook",
    },
}
