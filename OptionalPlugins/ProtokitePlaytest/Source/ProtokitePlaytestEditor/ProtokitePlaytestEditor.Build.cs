// Copyright 2022, Qwacks. Licensed under the MIT License - see LICENSE.md.

using UnrealBuildTool;

public class ProtokitePlaytestEditor : ModuleRules
{
	public ProtokitePlaytestEditor(ReadOnlyTargetRules Target) : base(Target)
	{
		PCHUsage = ModuleRules.PCHUsageMode.UseExplicitOrSharedPCHs;

		// Editor only: says what in this project's settings would stop a playtest before anyone presses Play. It reads
		// the Flock SDK's settings as well as the playtest plugin's, because a playtest session starts from a Flock one.
		PublicDependencyModuleNames.AddRange(
			new string[]
			{
				"Core",
				"CoreUObject",
				"Engine",
				"Flock",
				"ProtokitePlaytest",
			}
			);

		// The tests answer the lookup with the Flock SDK's own fake transport. Nothing else here includes its private headers.
		PrivateIncludePaths.Add(System.IO.Path.Combine(GetModuleDirectory("Flock"), "Private"));

		PrivateDependencyModuleNames.AddRange(
			new string[]
			{
				"UnrealEd",      // FEditorDelegates, to speak up as Play starts
				"MessageLog",    // the Play message log, where each finding appears with its fix
				"Settings",      // ISettingsModule, which opens the settings page a fix is made on
				"DeveloperSettings",
				"FlockEditor",   // FFlockVersionResolver, whose addresses Playtest ID is looked up at
				"Json",          // what the Flock SDK's HTTP client compiles into this module
				"JsonUtilities",
				"Slate",         // the toast that says what Playtest ID was resolved to
				"SlateCore",
			}
			);
	}
}
