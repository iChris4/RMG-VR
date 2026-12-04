#ifndef TEXTDRAWER_H
#define TEXTDRAWER_H

#include <memory>
#include "Types.h"
#include "Graphics/ShaderProgram.h"
#include "Graphics/FramebufferTextureFormats.h"

struct Atlas;

class TextDrawer
{
public:
	void init();

	void destroy();

	void drawText(const char *_pText, float x, float y) const;
	// In a given viewport; (sx, sy) scale font pixels to normalized device units.
	void drawText(const char *_pText, float x, float y, float sx, float sy, s32 X, s32 Y, s32 W, s32 H) const;

	void getTextSize(const char *_pText, float & _w, float & _h) const;
	void getTextSize(const char *_pText, float & _w, float & _h, float sx, float sy) const;

	void setTextColor(float * _color);

private:
	std::unique_ptr<Atlas> m_atlas;
	std::unique_ptr<graphics::TextDrawerShaderProgram> m_program;
};

extern TextDrawer g_textDrawer;

#endif // TEXTDRAWER_H
