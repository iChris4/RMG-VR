#pragma once
#include <Types.h>
#include "CombinerProgram.h"

namespace graphics {

	class ShaderProgram : public CombinerProgram
	{
	public:
		virtual ~ShaderProgram() {}

		void update(bool _force) override {}
		const CombinerKey & getKey() const override { return CombinerKey::getEmpty(); }
		bool usesTexture() const override {return true;}
		virtual bool usesTile(u32 _t) const override {return _t == 0 ? true : false;}
		virtual bool usesShade() const override {return false;}
		virtual bool usesLOD() const override {return false;}
		virtual bool usesHwLighting() const override {return false;}
		virtual bool getBinaryForm(std::vector<char> & _buffer) override {return false;}
	};

	class TexrectDrawerShaderProgram : public ShaderProgram
	{
	public:
		virtual void setTextureSize(u32 _width, u32 _height) = 0;
		virtual void setEnableAlphaTest(int _enable) = 0;
	};

	class TextDrawerShaderProgram : public ShaderProgram
	{
	public:
		virtual void setTextColor(float * _color) = 0;
	};

	// VR: draws a background, as the game drew it in its picture, into an eye's
	// view at infinity, and fills the rest of the view (see vr::Background).
	struct VRBackgroundParameters
	{
		f32 texSize[2];     // the background texture's size, in N64 pixels
		f32 eye[3][3];      // eye picture pixel (x, y, 1) to the game camera's direction: d[i] = eye[i] . (x, y, 1)
		f32 project[4];     // game camera tangent to picture pixel: x = t.x p0 + p1, y = t.y p2 + p3
		f32 tangents[4];    // the background's window in tangents: x0, x1, y0, y1
		f32 window[4];      // ... in picture pixels: x0, y0, x1, y1
		s32 mode;           // 0: black around, 1: mean colour, 2: edges drawn out, 3: rows continued (dome),
		                    // 4: the picture's repeating texture continued all around (tile)
		f32 lod;            // mip level of the colour averages
		f32 tile[4];        // mode 4: the picture's period in N64 pixels across and down (0: none down), and
		                    // picture pixels a radian of yaw and of elevation from the camera's axis
	};

	class VRBackgroundShaderProgram : public ShaderProgram
	{
	public:
		virtual void setParameters(const VRBackgroundParameters & _params) = 0;
	};
}
