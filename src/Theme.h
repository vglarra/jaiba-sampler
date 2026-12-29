#pragma once

#include <juce_gui_basics/juce_gui_basics.h>

// The sampler now uses one unified dark-green theme.  The old UiTheme enum is
// kept only so existing settings files and the theme menu remain readable; all
// values resolve to the same palette.
enum class UiTheme { Dark = 0, Green, Amber, Cyan, White };

struct ThemePalette
{
    juce::Colour background, card, cardBorder, padBackground;
    juce::Colour text, dimText, outline, accent;
    juce::Colour waveBackground, waveBorder, waveRulerBackground, waveRulerText, waveLine, waveLoading;
    juce::Colour traceEdge, traceCentre, crosshair, rulerLabel;
};

struct Theme
{
    static inline UiTheme current = UiTheme::Dark;

    // ── Strict palette tokens ────────────────────────────────────────────────
    static juce::Colour richBlack()       { return juce::Colour (0xFF021A1A); }
    static juce::Colour darkGreen()       { return juce::Colour (0xFF001C1C); }
    static juce::Colour bangladGreen()    { return juce::Colour (0xFF00E676); }
    static juce::Colour antiFlashWhite()  { return juce::Colour (0xFFF5F9F8); }
    static juce::Colour mutedGreen (float alpha = 0.25f)
    {
        return bangladGreen().withAlpha (alpha);
    }
    static juce::Colour warningRed()      { return juce::Colour (0xFFD9534F); }

    // Exclusive pad interaction states (pink/fuchsia RESERVED for pads only).
    static juce::Colour padIdleFill()      { return darkGreen(); }
    static juce::Colour padIdleBorder()    { return mutedGreen (0.25f); }
    static juce::Colour padIdleText()      { return antiFlashWhite().withAlpha (0.75f); }
    static juce::Colour padSelectedFill()  { return juce::Colour (0xFFE86CE6); }
    static juce::Colour padSelectedBorder(){ return antiFlashWhite(); }
    static juce::Colour padSelectedText()  { return richBlack(); }
    static juce::Colour padHitFill()       { return juce::Colour (0xFFFF00FF); }
    static juce::Colour padHitBorder()     { return antiFlashWhite(); }
    static juce::Colour padHitText()       { return antiFlashWhite(); }
    static juce::Colour padTriggeredFill() { return padHitFill(); }

    // The theme is always the unified green skin.
    static bool isTerminal() { return true; }

    static juce::Colour c (juce::uint32 argb) { return juce::Colour (argb); }

    static ThemePalette make (juce::uint32 bg, juce::uint32 card, juce::uint32 border, juce::uint32 pad,
                              juce::uint32 text, juce::uint32 dim, juce::uint32 outline, juce::uint32 accent,
                              juce::uint32 waveBg, juce::uint32 waveBorder, juce::uint32 rulerBg,
                              juce::uint32 rulerText, juce::uint32 waveLine, juce::uint32 waveLoading,
                              juce::uint32 traceEdge, juce::uint32 traceCentre,
                              juce::uint32 crosshair, juce::uint32 rulerLabel)
    {
        ThemePalette p;
        p.background          = c (bg);
        p.card                = c (card);
        p.cardBorder          = c (border);
        p.padBackground       = c (pad);
        p.text                = c (text);
        p.dimText             = c (dim);
        p.outline             = c (outline);
        p.accent              = c (accent);
        p.waveBackground      = c (waveBg);
        p.waveBorder          = c (waveBorder);
        p.waveRulerBackground = c (rulerBg);
        p.waveRulerText       = c (rulerText);
        p.waveLine            = c (waveLine);
        p.waveLoading         = c (waveLoading);
        p.traceEdge           = c (traceEdge);
        p.traceCentre         = c (traceCentre);
        p.crosshair           = c (crosshair);
        p.rulerLabel          = c (rulerLabel);
        return p;
    }

    static const ThemePalette& palette()
    {
        static const ThemePalette unified = make (
            0xFF021A1A, 0xFF001C1C, 0x6600E676, 0xFF021A1A,
            0xFFF5F9F8, 0xA6F5F9F8, 0x6600E676, 0xFF00E676,
            0xFF021A1A, 0x6600E676, 0xFF001C1C, 0xBFF5F9F8,
            0xFF00E676, 0xFF001C1C, 0xFF00E676, 0xFF00E676,
            0xBFF5F9F8, 0xBFF5F9F8);
        return unified;
    }

    static juce::Colour background()          { return palette().background; }
    static juce::Colour card()                { return palette().card; }
    static juce::Colour cardBorder()          { return palette().cardBorder; }
    static juce::Colour padBackground()       { return palette().padBackground; }
    static juce::Colour text()                { return palette().text; }
    static juce::Colour dimText()             { return palette().dimText; }
    static juce::Colour outline()             { return palette().outline; }
    static juce::Colour accent()              { return palette().accent; }

    static juce::Colour phosphor()            { return accent(); }
    static juce::Colour phosphorInactive()    { return darkGreen(); }

    static juce::Colour waveBackground()      { return palette().waveBackground; }
    static juce::Colour waveBorder()          { return palette().waveBorder; }
    static juce::Colour waveRulerBackground() { return palette().waveRulerBackground; }
    static juce::Colour waveRulerText()       { return palette().waveRulerText; }
    static juce::Colour waveLine()            { return palette().waveLine; }
    static juce::Colour waveLoading()         { return palette().waveLoading; }

    static juce::Colour traceEdge()           { return palette().traceEdge; }
    static juce::Colour traceCentre()         { return palette().traceCentre; }
    static juce::Colour crosshair()           { return palette().crosshair; }
    static juce::Colour rulerLabel()          { return palette().rulerLabel; }

    static juce::Colour gridLine (bool major)
    {
        return bangladGreen().withAlpha (major ? 0.40f : 0.25f);
    }

    static juce::Colour tickColour (bool major)
    {
        return major ? antiFlashWhite() : antiFlashWhite().withAlpha (0.50f);
    }
};

//==============================================================================
// Global LookAndFeel defaults so menus, dialogs, combo popups, text editors and
// scrollbars also use the unified dark-green palette.
//==============================================================================
class JaibaLookAndFeel : public juce::LookAndFeel_V4
{
public:
    JaibaLookAndFeel()
    {
        setColour (juce::PopupMenu::backgroundColourId,             Theme::darkGreen());
        setColour (juce::PopupMenu::textColourId,                   Theme::antiFlashWhite());
        setColour (juce::PopupMenu::headerTextColourId,             Theme::antiFlashWhite());
        setColour (juce::PopupMenu::highlightedBackgroundColourId,  Theme::bangladGreen());
        setColour (juce::PopupMenu::highlightedTextColourId,        Theme::richBlack());

        setColour (juce::AlertWindow::backgroundColourId,           Theme::darkGreen());
        setColour (juce::AlertWindow::textColourId,                 Theme::antiFlashWhite());
        setColour (juce::AlertWindow::outlineColourId,              Theme::mutedGreen (0.40f));

        setColour (juce::TextButton::buttonColourId,                Theme::darkGreen());
        setColour (juce::TextButton::buttonOnColourId,              Theme::bangladGreen());
        setColour (juce::TextButton::textColourOffId,               Theme::antiFlashWhite());
        setColour (juce::TextButton::textColourOnId,                Theme::richBlack());

        setColour (juce::ComboBox::backgroundColourId,              Theme::darkGreen());
        setColour (juce::ComboBox::textColourId,                    Theme::antiFlashWhite());
        setColour (juce::ComboBox::outlineColourId,                 Theme::mutedGreen (0.40f));
        setColour (juce::ComboBox::arrowColourId,                   Theme::bangladGreen());
        setColour (juce::ComboBox::buttonColourId,                  Theme::darkGreen());

        setColour (juce::ListBox::backgroundColourId,               Theme::richBlack());
        setColour (juce::ListBox::outlineColourId,                  Theme::mutedGreen (0.40f));
        setColour (juce::ListBox::textColourId,                     Theme::antiFlashWhite());

        setColour (juce::TextEditor::backgroundColourId,            Theme::darkGreen());
        setColour (juce::TextEditor::textColourId,                  Theme::antiFlashWhite());
        setColour (juce::TextEditor::outlineColourId,               Theme::mutedGreen (0.40f));
        setColour (juce::TextEditor::focusedOutlineColourId,        Theme::bangladGreen());
        setColour (juce::TextEditor::highlightColourId,             Theme::bangladGreen().withAlpha (0.35f));
        setColour (juce::TextEditor::highlightedTextColourId,       Theme::antiFlashWhite());
        setColour (juce::CaretComponent::caretColourId,             Theme::antiFlashWhite());

        setColour (juce::ScrollBar::backgroundColourId,             Theme::richBlack());
        setColour (juce::ScrollBar::trackColourId,                  Theme::darkGreen());
        setColour (juce::ScrollBar::thumbColourId,                  Theme::bangladGreen());

        setColour (juce::DocumentWindow::backgroundColourId,        Theme::richBlack());
        setColour (juce::ResizableWindow::backgroundColourId,       Theme::richBlack());
        setColour (juce::TooltipWindow::backgroundColourId,         Theme::darkGreen());
        setColour (juce::TooltipWindow::textColourId,               Theme::antiFlashWhite());
        setColour (juce::TooltipWindow::outlineColourId,            Theme::mutedGreen (0.40f));
    }
};
