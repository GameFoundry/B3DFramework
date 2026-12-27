//************************************* B3D Framework - Copyright 2026 Marko Pintera *************************************//
//*********** Licensed under the MIT license. See LICENSE.md for full terms. This notice is not to be removed. ***********//
#pragma once

#include "B3DPrerequisites.h"
#include "Utility/B3DModule.h"

namespace b3d
{
	class GUIStyleSheetCascade;
	class GUIStyleSheet;
	/** @addtogroup Resources
	 *  @{
	 */

	/**	Types of builtin meshes that are always available. */
	enum class B3D_SCRIPT_EXPORT() BuiltinMesh
	{
		Box,
		Sphere,
		Cone,
		Cylinder,
		Quad,
		Disc
	};

	/**	Types of builtin textures that are always available. */
	enum class B3D_SCRIPT_EXPORT() BuiltinTexture
	{
		White,
		Black,
		Normal,
		BokehFlare,
		White3D,
		Black3D
	};

	/** Types of builtin shaders that are always available. */
	enum class B3D_SCRIPT_EXPORT() BuiltinShader
	{
		Custom,
		/** Physically based shader used for opaque 3D geometry. */
		Standard,
		/** Physically based shader used for transparent 3D geometry. */
		Transparent,
		/** Special shader used for rendering particles without any lighting, with support for transparency. */
		ParticlesUnlit,
		/**
		 * Special shader used for rendering particles with lighting using the forward rendering pipeline (supports
		 * transparency).
		 */
		ParticlesLit,
		/**
		 * Special shader used for rendering particles with lighting using the deferred rendering pipeline (no support
		 * for transparency).
		 */
		ParticlesLitOpaque,
		/** Special shader used for rendering decals that project onto other geometry. */
		Decal
	};

	/**	Holds references to built-in resources used by the core engine. */
	class B3D_SCRIPT_EXPORT() BuiltinResources : public Module<BuiltinResources>
	{
	public:
		BuiltinResources() = default;
		B3D_EXPORT ~BuiltinResources();

		/** Returns the default style sheet used by the GUI, if no other style sheet is provided. */
		const HGUIStyleSheet& GetDefaultGUIStyleSheet() const { return mDefaultGUIStyleSheet; }

		/** Returns the default style sheet for GUI elements. */
		TShared<const GUIStyleSheetCascade> GetDefaultGUIStyleSheetCascade() const { return mDefaultGUIStyleSheetCascade; }

		/**	Returns a small entirely white texture. */
		B3D_SCRIPT_EXPORT(Property(Getter), ExportName(WhiteSpriteTexture))
		B3D_NO_RREF const HSpriteTexture& GetWhiteSpriteTexture() const { return mWhiteSpriteTexture; }

		/**	Returns a dummy 2x2 texture that may be used when no other is available. Don't modify the returned texture. */
		const HTexture& GetDummyTexture() const { return mDummyTexture; }

		/**	Returns image data for an arrow cursor, along with its hotspot. */
		B3D_EXPORT const PixelData& GetCursorArrow(Vector2I& hotSpot);

		/**	Returns image data for an arrow with dragged object cursor, along with its hotspot. */
		B3D_EXPORT const PixelData& GetCursorArrowDrag(Vector2I& hotSpot);

		/**	Returns image data for a wait cursor, along with its hotspot. */
		B3D_EXPORT const PixelData& GetCursorWait(Vector2I& hotSpot);

		/**	Returns image data for an "I" beam cursor, along with its hotspot. */
		B3D_EXPORT const PixelData& GetCursorIBeam(Vector2I& hotSpot);

		/**	Returns image data for a NESW resize cursor, along with its hotspot. */
		B3D_EXPORT const PixelData& GetCursorSizeNesw(Vector2I& hotSpot);

		/**	Returns image data for a NS resize cursor, along with its hotspot. */
		B3D_EXPORT const PixelData& GetCursorSizeNs(Vector2I& hotSpot);

		/**	Returns image data for a NWSE resize cursor, along with its hotspot. */
		B3D_EXPORT const PixelData& GetCursorSizeNwse(Vector2I& hotSpot);

		/**	Returns image data for a WE resize cursor, along with its hotspot. */
		B3D_EXPORT const PixelData& GetCursorSizeWe(Vector2I& hotSpot);

		/**	Returns image data for a deny cursor, along with its hotspot. */
		B3D_EXPORT const PixelData& GetCursorDeny(Vector2I& hotSpot);

		/**	Returns image data for a move left-right cursor, along with its hotspot. */
		B3D_EXPORT const PixelData& GetCursorMoveLeftRight(Vector2I& hotSpot);

		/**	Returns the default application icon. */
		B3D_EXPORT const PixelData& GetFrameworkIcon();

		/**	Returns one of the builtin shader types. */
		B3D_SCRIPT_EXPORT()
		B3D_NO_RREF B3D_EXPORT HShader GetBuiltinShader(BuiltinShader type) const;

		/**	Creates a material used for textual sprite rendering (for example text in GUI). */
		B3D_EXPORT HMaterial CreateSpriteTextMaterial() const;

		/**	Creates a material used for image sprite rendering (for example images in GUI). */
		B3D_EXPORT HMaterial CreateSpriteImageMaterial() const;

		/** Creates a material used for antialiased line rendering (for example curve rendering in GUI). */
		B3D_EXPORT HMaterial CreateSpriteLineMaterial() const;

		/**	Retrieves one of the builtin meshes. */
		B3D_SCRIPT_EXPORT()
		B3D_NO_RREF B3D_EXPORT HMesh GetMesh(BuiltinMesh mesh) const;

		/**
		 * Loads a shader at the specified path.
		 *
		 * @param[in]	path	Path relative to the default shader folder with no file extension.
		 */
		B3D_SCRIPT_EXPORT()
		B3D_NO_RREF B3D_EXPORT HShader GetShader(const Path& path) const;

		/** Attempts to return a font of the given font family. Returns the default font is provided font is not found. */
		B3D_SCRIPT_EXPORT()
		B3D_NO_RREF B3D_EXPORT HFont GetFont(const String& font) const; // TODO: This needs to perform a lookup in the project library. See method implementation for more information.

		/** Returns the virtual path of the font file with the provided name, or nothing if no such font is available. */
		B3D_EXPORT TOptional<Path> TryResolveFontPath(const String& font) const;

		/**
		 * Loads the shader with the specified name from the cache if available, or compiles the shader from source if not available.
		 *
		 * @param	path		Absolute path to the shader source file.
		 * @return				Valid shader if successful, or null otherwise.
		 */
		B3D_SCRIPT_EXPORT()
		B3D_NO_RREF B3D_EXPORT HShader GetOrCompileShader(const Path& path) const;

		/** Returns the default font used by the engine. */
		B3D_SCRIPT_EXPORT(Property(Getter), ExportName(DefaultFont))
		B3D_NO_RREF HFont GetDefaultFont() const { return mFont; }

		/**	Retrieves one of the builtin textures. */
		B3D_SCRIPT_EXPORT()
		B3D_EXPORT static HTexture GetTexture(BuiltinTexture type);

		/**	Returns absolute path to the builtin shader folder where raw shader files are located. */
		B3D_EXPORT static Path GetShaderFolder();

		/** Returns the folder holding unit test resources. */
		B3D_EXPORT static Path GetUnitTestDataFolder();

		/**	Returns absolute path to the builtin shader include folder. */
		B3D_EXPORT static Path GetShaderIncludeFolder();

		/**	Returns absolute path to the builtin icons folder. */
		B3D_EXPORT static Path GetIconFolder();

#if B3D_WITH_EDITOR
		/**	Returns absolute path to the editor builtin shader include folder. */
		B3D_EXPORT static Path GetEditorShaderIncludeFolder();
#endif

		/** Virtual path prefix that may be used for accessing all builtin resources managed by this class. */
		static constexpr const char* kVirtualPathPrefix = "/B3D/EngineData/";

		static constexpr const char* kIconTextureName = "bsfIcon.png";
		static constexpr const char* kMultiLineLabelStyle = "MultiLineLabel";

		static constexpr const char* kShaderFolder = "Shaders/";
		static constexpr const char* kCursorFolder = "Cursors/";
		static constexpr const char* kIconFolder = "Icons/";
		static constexpr const char* kIcoN3DFolder = "Icons3D/";
		static constexpr const char* kSkinFolder = "Skin/";
		static constexpr const char* kAnimatedSpritesFolder = "AnimatedSprites/";
		static constexpr const char* kShaderIncludeFolder = "Shaders/Includes/";
		static constexpr const char* kMeshFolder = "Meshes/";
		static constexpr const char* kTextureFolder = "Textures/";
		static constexpr const char* kSpriteFolder = "Sprites/";
		static constexpr const char* kFontsFolder = "Fonts/";
		static constexpr const char* kUnitTestDataFolder = "UnitTestData/";

		/**
		 * Cache prefix under which surface (non renderer-material) builtin shaders are resolved by ShaderRegistry, and the
		 * key the offline shader cook writes them under.
		 */
		static constexpr const char* kBuiltinShaderCachePrefix = "BuiltinShaders/";

		static constexpr const char* kMeshSphereFile = "Sphere";
		static constexpr const char* kMeshBoxFile = "Box";
		static constexpr const char* kMeshConeFile = "Cone";
		static constexpr const char* kMeshCylinderFile = "Cylinder";
		static constexpr const char* kMeshQuadFile = "Quad";
		static constexpr const char* kMeshDiscFile = "Disc";

		static constexpr const char* kTextureWhiteFile = "White";
		static constexpr const char* kTextureBlackFile = "Black";
		static constexpr const char* kTextureNormalFile = "Normal";
		static constexpr const char* kTextureWhite3DFile = "White3D";
		static constexpr const char* kTextureBlack3DFile = "Black3D";

		static constexpr const char* kDefaultFontName = "arial.ttf";
		static constexpr const u32 kDefaultFontSize = 8;

		static constexpr const char* kGuiSkinFile = "GUISkin";

	private:
		B3D_EXPORT void OnStartUp() override;

		/**	Loads a GUI skin texture with the specified filename. */
		HSpriteTexture GetSkinTexture(const String& name) const;

		/**	Loads a cursor texture with the specified filename. */
		HTexture GetCursorTexture(const String& name) const;

		HGUIStyleSheet mDefaultGUIStyleSheet;
		TShared<GUIStyleSheetCascade> mDefaultGUIStyleSheetCascade;
		HFont mFont;

		TShared<PixelData> mCursorArrow;
		TShared<PixelData> mCursorArrowDrag;
		TShared<PixelData> mCursorArrowLeftRight;
		TShared<PixelData> mCursorIBeam;
		TShared<PixelData> mCursorDeny;
		TShared<PixelData> mCursorWait;
		TShared<PixelData> mCursorSizeNESW;
		TShared<PixelData> mCursorSizeNS;
		TShared<PixelData> mCursorSizeNWSE;
		TShared<PixelData> mCursorSizeWE;
		TShared<PixelData> mFrameworkIcon;

		HSpriteTexture mWhiteSpriteTexture;

		HTexture mDummyTexture;

		HShader mShaderSpriteText;
		HShader mShaderSpriteImage;
		HShader mShaderSpriteLine;
		HShader mShaderDiffuse;
		HShader mShaderTransparent;
		HShader mShaderParticlesUnlit;
		HShader mShaderParticlesLit;
		HShader mShaderParticlesLitOpaque;
		HShader mShaderDecal;

		mutable UnorderedMap<Path, HShader> mCompiledShaders;

		Path mBuiltinRawDataFolder;
		Path mBuiltinDataFolder;

		static const String kWhiteTex;

		static const String kCursorArrowTex;
		static const String kCursorArrowDragTex;
		static const String kCursorArrowLeftRightTex;
		static const String kCursorIBeamTex;
		static const String kCursorDenyTex;
		static const String kCursorWaitTex;
		static const String kCursorSizeNeswTex;
		static const String kCursorSizeNsTex;
		static const String kCursorSizeNwseTex;
		static const String kCursorSizeWeTex;

		static const Vector2I kCursorArrowHotspot;
		static const Vector2I kCursorArrowDragHotspot;
		static const Vector2I kCursorArrowLeftRightHotspot;
		static const Vector2I kCursorIBeamHotspot;
		static const Vector2I kCursorDenyHotspot;
		static const Vector2I kCursorWaitHotspot;
		static const Vector2I kCursorSizeNeswHotspot;
		static const Vector2I kCursorSizeNsHotspot;
		static const Vector2I kCursorSizeNwseHotspot;
		static const Vector2I kCursorSizeWeHotspot;

		static const String kShaderSpriteTextFile;
		static const String kShaderSpriteImageFile;
		static const String kShaderSpriteLineFile;
	};

	/**	Provides easy access to BuiltinResources. */
	B3D_EXPORT BuiltinResources& GetBuiltinResources();

	/** @} */

	namespace render
	{
		/** @addtogroup Renderer
		 *  @{
		 */

		/**	Built-in engine resources available to the render thread. */
		class BuiltinResources : public Module<BuiltinResources>
		{
		public:
			TShared<Texture> WhiteTexture2D;
			TShared<Texture> BlackTexture2D;
			TShared<Texture> NormalTexture2D;
			TShared<Texture> WhiteTexture3D;
			TShared<Texture> BlackTexture3D;

		private:
			friend class b3d::BuiltinResources;
		};

		/** @} */
	} // namespace render

	/** @} */
} // namespace b3d
