/* SPDX-License-Identifier: MPL-2.0 */
#pragma once
/* The section zoom (the desktop plugin's window only, not the MPC's): a click on a section's name, or on the little
 * magnifier beside it, shows that section as large as the window allows, sharp and fully playable. The X, ESC, a click
 * beside the section or on its name again brings the whole panel back.
 *
 * The editor owns a szoom::Driver: it moves and scales the panel (an affine transform, animated), lays a veil over
 * the rest of the panel and makes the sections' names clickable (a magnifier shows under the mouse). The MPC skin's
 * pictures, made from the panel alone, have none of it. A panel that can draw a
 * part of its picture again gives it a szoom::Sharp: under a zoom the whole panel's picture stays at the size it has
 * without the zoom (at the zoom's size it would be hundreds of megabytes), and the shown section gets a sharp picture
 * of its own. */
#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <memory>
#include <vector>

namespace szoom
{
/* a section: its area and where its name is (the click), both in the panel's own coordinates */
struct Section
{
    juce::Rectangle<float> area, tab;
};

/* the sections, as the panel's picture draws them: a frame-drawing function calls record(), collect() gathers them
 * (the picture drawn once, into a tiny image) */
inline std::vector<Section> *&recording()
{
    static thread_local std::vector<Section> *r = nullptr;
    return r;
}
inline void record(juce::Rectangle<float> area, juce::Rectangle<float> tab)
{
    if (auto *r = recording())
        r->push_back({area, tab});
}
inline std::vector<Section> collect(const std::function<void(juce::Graphics &)> &paintPicture)
{
    std::vector<Section> v;
    juce::Image img(juce::Image::RGB, 4, 4, false);
    {
        juce::Graphics g(img);
        recording() = &v;
        paintPicture(g);
        recording() = nullptr;
    }
    return v;
}

/* the panel's side: its picture under a zoom */
struct Sharp
{
    juce::Rectangle<float> r;   /* the shown section (empty: none) */
    float rel = 1.0f;           /* the zoom, relative to the whole panel's size in the window */
    bool moving = false;        /* (animating: the pictures only stretched, nothing made anew) */
    juce::Image cache;
    float cacheDensity = 0.0f;
    std::function<void()> changed;   /* (set by the driver: the panel repaints) */

    /* the density to make the whole panel's picture at (density: the screen's, as the Graphics has it) */
    float full(float density) const { return r.isEmpty() ? density : density / rel; }
    /* for a panel that cannot draw a part of itself: the whole picture, under a zoom, at most this many pixels */
    float fullCapped(float density, float W, float H, float megapixels = 24.0f) const
    {
        if (r.isEmpty())
            return density;
        float cap = std::sqrt(megapixels * 1.0e6f / (W * H));
        return juce::jmax(density / rel, juce::jmin(density, cap));
    }
    /* whether the whole picture is to be made again (made at made, now wanted at want) */
    bool remake(const juce::Image &picture, float made, float want) const
    {
        return picture.isNull() || (!moving && std::fabs(want - made) > 0.01f);
    }
    /* the shown section, sharp: paintPart(g, density) paints the panel's picture (g already moved and scaled) */
    void draw(juce::Graphics &g, float density, float fullDensity, const std::function<void(juce::Graphics &, float)> &paintPart)
    {
        if (r.isEmpty() || moving || density <= fullDensity * 1.02f)
            return;
        if (!cache.isValid() || std::fabs(density - cacheDensity) > 0.02f) {
            cacheDensity = density;
            const float zd = juce::jmin(density, 8.0f);
            cache = juce::Image(juce::Image::RGB, juce::jmax(1, (int)std::ceil(r.getWidth() * zd)), juce::jmax(1, (int)std::ceil(r.getHeight() * zd)), true);
            juce::Graphics zg(cache);
            zg.addTransform(juce::AffineTransform::translation(-r.getX(), -r.getY()).scaled(zd));
            paintPart(zg, zd);
        }
        g.drawImage(cache, r, juce::RectanglePlacement::stretchToFit);
    }
};

class Driver;

/* a section's name on the panel: a click zooms; under the mouse a small magnifier after it says so */
class Tab : public juce::Component
{
public:
    Tab(Driver &d, int i, juce::Colour c) : driver(d), index(i), colour(c)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        setTitle("Zoom");
    }
    void paint(juce::Graphics &g) override
    {
        if (!hover)   /* (the panel as it is: the pill and magnifier only under the mouse) */
            return;
        auto b = getLocalBounds().toFloat();
        g.setColour(juce::Colour(0xff232427).withAlpha(0.88f));
        g.fillRoundedRectangle(b.reduced(0.5f), 3.0f);
        g.setColour(colour.withMultipliedAlpha(0.32f));
        g.drawRoundedRectangle(b.reduced(0.5f), 3.0f, 1.0f);
        float d = juce::jmin(b.getHeight() * 0.62f, 11.0f);
        juce::Point<float> c(b.getRight() - d * 0.5f - 2.5f, b.getCentreY() - d * 0.08f);
        auto ring = juce::Rectangle<float>(d * 0.72f, d * 0.72f).withCentre(c.translated(-d * 0.1f, -d * 0.1f));
        g.setColour(colour.withMultipliedAlpha(0.92f));
        g.drawEllipse(ring, juce::jmax(1.2f, d * 0.13f));
        auto h0 = ring.getCentre() + juce::Point<float>(ring.getWidth() * 0.36f, ring.getWidth() * 0.36f);
        g.drawLine(h0.x, h0.y, h0.x + d * 0.3f, h0.y + d * 0.3f, juce::jmax(1.6f, d * 0.18f));
    }
    void mouseEnter(const juce::MouseEvent &) override { hover = true; repaint(); }
    void mouseExit(const juce::MouseEvent &) override { hover = false; repaint(); }
    void mouseDown(const juce::MouseEvent &e) override;

private:
    Driver &driver;
    int index;
    juce::Colour colour;
    bool hover = false;
};

/* the veil round the shown section, and the X */
class Shade : public juce::Component
{
public:
    Shade(Driver &d, juce::Colour c, juce::Colour top, juce::Colour bottom)
        : driver(d), accent(c), closeTop(top), closeBottom(bottom)
    {
        setInterceptsMouseClicks(true, false);
        setWantsKeyboardFocus(true);
    }
    juce::Rectangle<float> hole;   /* (the section, in the editor's coordinates) */
    Driver &driver;
    juce::Rectangle<float> closeBox() const
    {
        float d = juce::jlimit(26.0f, 38.0f, hole.getWidth() * 0.05f);
        auto b = juce::Rectangle<float>(hole.getRight() - d * 0.6f, hole.getY() - d * 0.4f, d, d);
        return b.constrainedWithin(getLocalBounds().toFloat().reduced(2.0f));
    }
    bool hitTest(int x, int y) override
    {
        juce::Point<float> p((float)x, (float)y);
        return closeBox().contains(p) || !hole.contains(p);
    }
    void paint(juce::Graphics &g) override
    {
        using namespace juce;
        Path veil;
        veil.addRectangle(getLocalBounds().toFloat());
        veil.addRoundedRectangle(hole.expanded(3.0f), 6.0f);
        veil.setUsingNonZeroWinding(false);
        g.setColour(Colours::black.withAlpha(0.74f));
        g.fillPath(veil);
        auto c = closeBox();   /* the X: a round dark button, the cross in the panel's own colour */
        g.setColour(Colours::black.withAlpha(0.55f));
        g.fillEllipse(c.translated(0.0f, 2.0f));
        g.setGradientFill(ColourGradient(hoverClose ? closeTop.brighter(0.24f) : closeTop, c.getX(), c.getY(),
                                         hoverClose ? closeBottom.brighter(0.14f) : closeBottom, c.getRight(),
                                         c.getBottom(), false));
        g.fillEllipse(c);
        g.setColour(hoverClose ? accent.withMultipliedAlpha(0.55f) : Colours::white.withAlpha(0.18f));
        g.drawEllipse(c.reduced(0.7f), hoverClose ? 1.5f : 1.2f);
        g.setColour(hoverClose ? Colours::white : accent);
        auto x = c.reduced(c.getWidth() * 0.33f);
        g.drawLine({x.getTopLeft(), x.getBottomRight()}, 2.4f);
        g.drawLine({x.getTopRight(), x.getBottomLeft()}, 2.4f);
        if (hoverClose) {
            auto hint = Rectangle<float>(34.0f, 16.0f).withCentre({c.getCentreX(), c.getBottom() + 11.0f})
                            .constrainedWithin(getLocalBounds().toFloat().reduced(2.0f));
            g.setColour(Colours::black.withAlpha(0.78f));
            g.fillRoundedRectangle(hint, 3.0f);
            g.setColour(accent.withMultipliedAlpha(0.85f));
            g.setFont(Font(FontOptions(10.5f, Font::bold)));
            g.drawText("ESC", hint.toNearestInt(), Justification::centred);
        }
    }
    void mouseDown(const juce::MouseEvent &) override;
    void mouseMove(const juce::MouseEvent &e) override
    {
        const bool over = closeBox().contains(e.position);
        setMouseCursor(over ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
        if (over == hoverClose)
            return;
        hoverClose = over;
        repaint();
    }
    void mouseExit(const juce::MouseEvent &) override
    {
        if (!hoverClose)
            return;
        hoverClose = false;
        repaint();
    }
    bool keyPressed(const juce::KeyPress &k) override;

private:
    juce::Colour accent, closeTop, closeBottom;
    bool hoverClose = false;
};

class Driver : private juce::Timer
{
public:
    /* W, H: the panel's own size; accent: the X's colour; tabColour: the magnifiers'; closeTop, closeBottom: the X
     * button's gradient; sharp: the panel's (or null) */
    Driver(juce::Component &editorComp, juce::Component &panelComp, float panelW, float panelH, juce::Colour accent,
           juce::Colour tabColour, juce::Colour closeTop, juce::Colour closeBottom, Sharp *sharpPart = nullptr)
        : editor(editorComp), panel(panelComp), W(panelW), H(panelH), tabCol(tabColour), sharp(sharpPart),
          shade(*this, accent, closeTop, closeBottom)
    {
        editor.addChildComponent(shade);
        if (sharp != nullptr)
            sharp->changed = [this] { panel.repaint(); };
    }
    ~Driver() override { stopTimer(); }

    /* the sections (their names get clickable on the panel; changing views exits any active zoom cleanly) */
    void setSections(std::vector<Section> s)
    {
        if (zoomed >= 0) {
            stopTimer();
            setMoving(false);
            zoomed = -1;
            shade.setVisible(false);
            setSharp({}, 1.0f);
            panel.setTransform(transform(-1));
        }
        tabs.clear();
        sections = std::move(s);
        for (int i = 0; i < (int)sections.size(); i++) {
            auto t = std::make_unique<Tab>(*this, i, tabCol);
            panel.addAndMakeVisible(*t);
            t->setBounds(sections[(size_t)i].tab.getSmallestIntegerContainer());
            tabs.push_back(std::move(t));
        }
    }
    const std::vector<Section> &getSections() const { return sections; }
    /* a panel that changes its size (another layout): the zoom ends */
    void setPanelSize(float panelW, float panelH)
    {
        W = panelW;
        H = panelH;
        stopTimer();
        setMoving(false);
        if (zoomed >= 0) {
            zoomed = -1;
            shade.setVisible(false);
            setSharp({}, 1.0f);
        }
    }

    /* the editor's resized(): in place of the panel's plain scale */
    void resized()
    {
        shade.setBounds(editor.getLocalBounds());
        if (isTimerRunning()) {   /* (the window changed mid-animation: straight there) */
            stopTimer();
            setMoving(false);
        }
        auto m = transform(zoomed);
        panel.setTransform(m);
        if (zoomed >= 0) {
            setSharp(shown(zoomed), m.mat00 / scale());
            shade.hole = shown(zoomed).transformedBy(m);
            shade.repaint();
        }
    }

    void zoomTo(int section)
    {
        if (section >= (int)sections.size() || section == zoomed)
            section = -1;   /* (its name again: back) */
        zoomed = section;
        from = panel.getTransform();
        to = transform(section);
        start = juce::Time::getMillisecondCounterHiRes() - (editor.isShowing() ? 0.0 : 1000.0);   /* (not on screen: at once) */
        setMoving(true);
        if (section >= 0) {
            shade.setVisible(true);
            shade.toFront(false);
            if (editor.isShowing())
                shade.grabKeyboardFocus();
        }
        startTimerHz(60);
        animate();
    }
    int zoomedSection() const { return zoomed; }

private:
    float scale() const { return (float)editor.getWidth() / W; }
    /* what a zoom shows: the section with its name */
    juce::Rectangle<float> shown(int i) const { return sections[(size_t)i].area.getUnion(sections[(size_t)i].tab); }
    juce::AffineTransform transform(int section) const
    {
        const float s = scale();
        if (section < 0)
            return juce::AffineTransform::scale(s);
        /* the section (and a margin) as large as the window allows, in its middle; at most 3.5 times the panel's size;
         * at the panel's edge the panel still fills the window (nothing beyond it), the section a little off centre */
        auto r = shown(section).expanded(14.0f);
        const float ew = (float)editor.getWidth(), eh = (float)editor.getHeight();
        float z = juce::jmin(ew / r.getWidth(), eh / r.getHeight(), s * 3.5f);
        float tx = (ew - r.getWidth() * z) * 0.5f - r.getX() * z;
        float ty = (eh - r.getHeight() * z) * 0.5f - r.getY() * z;
        tx = juce::jlimit(juce::jmin(0.0f, ew - W * z), 0.0f, tx);
        ty = juce::jlimit(juce::jmin(0.0f, eh - H * z), 0.0f, ty);
        return juce::AffineTransform::scale(z).translated(tx, ty);
    }
    void setMoving(bool m)
    {
        if (sharp != nullptr)
            sharp->moving = m;
    }
    void setSharp(juce::Rectangle<float> r, float rel)
    {
        if (sharp == nullptr)
            return;
        sharp->r = r;
        sharp->rel = r.isEmpty() ? 1.0f : juce::jmax(1.0f, rel);
        sharp->cache = {};
        sharp->cacheDensity = 0.0f;
        panel.repaint();
    }
    void timerCallback() override { animate(); }
    void animate()
    {
        double t = juce::jlimit(0.0, 1.0, (juce::Time::getMillisecondCounterHiRes() - start) / 240.0);
        float e = (float)(1.0 - std::pow(1.0 - t, 3.0));   /* (eases out) */
        auto lerp = [e](float a, float b) { return a + (b - a) * e; };
        juce::AffineTransform m(lerp(from.mat00, to.mat00), 0.0f, lerp(from.mat02, to.mat02), 0.0f, lerp(from.mat11, to.mat11),
                                lerp(from.mat12, to.mat12));
        panel.setTransform(m);
        if (zoomed >= 0) {
            shade.hole = shown(zoomed).transformedBy(m);
            shade.repaint();
        }
        if (t >= 1.0) {
            stopTimer();
            setMoving(false);
            if (zoomed >= 0)
                setSharp(shown(zoomed), to.mat00 / scale());
            else {
                setSharp({}, 1.0f);
                shade.setVisible(false);
            }
            panel.repaint();
        }
    }

    juce::Component &editor, &panel;
    float W, H;
    juce::Colour tabCol;
    Sharp *sharp;
    std::vector<Section> sections;
    std::vector<std::unique_ptr<Tab>> tabs;
    int zoomed = -1;
    juce::AffineTransform from, to;
    double start = 0.0;

public:
    Shade shade;   /* (last: made after the rest, gone before it) */
};

inline void Tab::mouseDown(const juce::MouseEvent &e)
{
    if (!e.mods.isPopupMenu())
        driver.zoomTo(index);
}
inline void Shade::mouseDown(const juce::MouseEvent &) { driver.zoomTo(-1); }
inline bool Shade::keyPressed(const juce::KeyPress &k)
{
    if (k == juce::KeyPress::escapeKey && driver.zoomedSection() >= 0) {
        driver.zoomTo(-1);
        return true;
    }
    return false;
}

/* a section's name's place, from where it is printed: the text's width (in that font) and room for the magnifier */
inline juce::Rectangle<float> tabFor(const juce::String &title, const juce::Font &f, float x, float y, float h,
                                     juce::Justification just = juce::Justification::centredLeft, float boxW = 0.0f)
{
    juce::GlyphArrangement ga;
    ga.addLineOfText(f, title, 0.0f, 0.0f);
    float w = ga.getBoundingBox(0, -1, true).getWidth() + h * 0.9f + 4.0f;
    if (just.testFlags(juce::Justification::horizontallyCentred) && boxW > 0.0f)
        x += (boxW - (w - h * 0.9f - 4.0f)) * 0.5f;
    else if (just.testFlags(juce::Justification::right) && boxW > 0.0f)
        x += boxW - (w - h * 0.9f - 4.0f);
    return {x - 2.0f, y, w + 2.0f, h};
}
} // namespace szoom
