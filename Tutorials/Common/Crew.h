#pragma once

#include "UI/Theme.h"

#include "imgui.h"

namespace Tutorial
{
    // Draws in the units of a small world: x to the right, y upwards from the ground. A pen of its own for each figure
    // squashes it, turns it round with a negative width and puts it on its head with a negative height.
    struct Pen
    {
        ImDrawList* List;
        ImVec2 Zero;
        ImVec2 Unit;

        ImVec2 At(float x, float y) const { return ImVec2(Zero.x + x * Unit.x, Zero.y - y * Unit.y); }
        Pen From(float x, float y, float wide = 1.0f, float tall = 1.0f) const { return { List, At(x, y), ImVec2(Unit.x * wide, Unit.y * tall) }; }
        void Box(float left, float bottom, float right, float top, const ImVec4& color, float round = 0.0f, ImDrawFlags corners = 0) const;
        void Disc(float x, float y, float radius, const ImVec4& color, float tall = 0.0f) const;
        void Ring(float x, float y, float radius, float thick, const ImVec4& color) const;
        void Line(float x1, float y1, float x2, float y2, float thick, const ImVec4& color) const;
        void Bow(float x1, float y1, float x2, float y2, float x3, float y3, float thick, const ImVec4& color) const;
        void Tip(float x1, float y1, float x2, float y2, float x3, float y3, const ImVec4& color) const;
        void Star(float x, float y, float radius, const ImVec4& color) const;
        // The text with its middle at x and its lower edge at y, height in pixels.
        void Text(float x, float y, float height, const ImVec4& color, const char* text) const;
    };

    enum class Face
    {
        Calm,
        Happy,
        Afraid,
        Hurt,
        Angry,
        Down
    };

    // From 0 to 1, `rate` times a second.
    float Phase(float rate, float offset = 0.0f);
    // From 0 to 1 and back.
    float Swing(float rate, float offset = 0.0f);
    // The same number between 0 and 1 for the same index: where things stand that only have to look scattered.
    float Scatter(int index);

    // The figures stand at the zero of their pen and look to the right. Step is how far they have walked.
    // You: a small chip with a face, 1.2 wide and 1.6 high. Your friend has another colour.
    void Chip(const Pen& pen, Face face, float step, bool hit, const ImVec4& color = ManifoldTheme::Accent);
    // Its cannon, pushed back by `recoil` (0 to 1).
    void Cannon(const Pen& pen, float recoil);
    // The other side: a round bug with feelers.
    void Bug(const Pen& pen, Face face, float step, bool hit);

    // An owl, 2 wide and 2.4 high. It looks from -1 (left) to 1, asleep it does not look at all.
    void Owl(const Pen& pen, float look, bool asleep);

    struct Air
    {
        ImVec4 High;
        ImVec4 Low;
    };

    // Stars, clouds and a moon of that size at a share of the picture.
    void Sky(const Pen& pen, float width, float top, const Air& air, float shift, const ImVec2& moon = ImVec2(0.76f, 0.80f), float size = 0.075f);
    // Two rows of hills with trees. Another seed puts them somewhere else.
    void Hills(const Pen& pen, float width, float top, const Air& air, float shift, int seed = 0);
    // A board with grass on it.
    void Ground(const Pen& pen, float width, float depth, const ImVec4& grass = ManifoldTheme::Accent);
    void Fireflies(const Pen& pen, float width, float top);
    // All of that up to `top`, and the ground below. Shift moves the hills, the far ones less.
    void Night(const Pen& pen, float width, float top, float depth, int mood, float shift);
    // Age runs from 0 to 1.
    void Sparks(const Pen& pen, float x, float y, float age, const ImVec4& color);
    // Light that is strongest in its middle and gone at its edge.
    void Glow(const Pen& pen, float x, float y, float wide, float tall, const ImVec4& color);
    void Dizzy(const Pen& pen, float x, float y);
    void Confetti(const Pen& pen, float width, float top);
    // A rounded bar that is filled as far as `share` says.
    void Gauge(const Pen& pen, float left, float right, float y, float share, const ImVec4& color);
    // Lays the colour behind a picture over its corners, so that they are round.
    void RoundCorners(ImDrawList* list, const ImVec2& from, const ImVec2& to, const ImVec4& behind);

    // A strip of the night in a page, as wide as there is room, on that colour.
    struct Strip
    {
        Strip(int mood, const ImVec4& behind);
        ~Strip();
        Strip(const Strip&) = delete;
        Strip& operator=(const Strip&) = delete;

        Pen Ground;
        float Width;
        ImVec2 From;
        ImVec2 To;
        ImVec4 Behind;
    };

    // The strip with both sides on it, who jump when there is something to celebrate.
    void Banner(const char* words, bool party);
}
