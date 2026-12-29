#include <juce_gui_basics/juce_gui_basics.h>
#include "JuceHeader.h"
#include "MainComponent.h"
#include <cstdio>

class SamplerApplication : public juce::JUCEApplication
{
public:
    SamplerApplication()
    {
        printf("DEBUG: SamplerApplication constructor\n");
        fflush(stdout);
    }
    
    const juce::String getApplicationName() override { return "Jaiba Sampler"; }
    const juce::String getApplicationVersion() override { return ProjectInfo::versionString; }
    
    void initialise(const juce::String&) override
    {
        printf("DEBUG: initialise() started\n");
        fflush(stdout);

        juce::LookAndFeel::setDefaultLookAndFeel (&themeLaf);
        mainWindow.reset(new MainWindow(getApplicationName()));
        
        printf("DEBUG: initialise() completed\n");
        fflush(stdout);
    }
    
    void shutdown() override
    {
        printf("DEBUG: shutdown()\n");
        fflush(stdout);
        mainWindow = nullptr;
        juce::LookAndFeel::setDefaultLookAndFeel (nullptr);
    }
    
private:
    class MainWindow : public juce::DocumentWindow
    {
    public:
        MainWindow(juce::String name)
            : DocumentWindow(name,
                           juce::Desktop::getInstance().getDefaultLookAndFeel()
                               .findColour(juce::ResizableWindow::backgroundColourId),
                           juce::DocumentWindow::allButtons)
        {
            printf("DEBUG: MainWindow constructor started\n");
            fflush(stdout);
            
            setUsingNativeTitleBar(true);
            printf("DEBUG: setUsingNativeTitleBar completed\n");
            fflush(stdout);
            
            printf("DEBUG: Creating MainComponent...\n");
            fflush(stdout);
            
            auto* mainComp = new MainComponent();
            printf("DEBUG: MainComponent created, setting content...\n");
            fflush(stdout);
            
            setContentOwned(mainComp, true);
            printf("DEBUG: setContentOwned completed\n");
            fflush(stdout);
            
            setResizable(true, true);

            // Touch panel: open maximised inside the screen work area instead of
            // centring a fixed-size window that can end up taller than the screen
            // (which pushed the top bar and the footer off-screen).
            const auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay();
            if (display != nullptr)
            {
                const auto area = display->userArea;
                setBounds (area.getX(), area.getY(), area.getWidth(), area.getHeight());
                printf("DEBUG: setBounds to work area %d x %d\n", area.getWidth(), area.getHeight());
            }
            else
            {
                centreWithSize (getWidth(), getHeight());
            }
            fflush(stdout);

            setVisible(true);
            printf("DEBUG: setVisible completed\n");
            fflush(stdout);

            printf("DEBUG: MainWindow constructor completed\n");
            fflush(stdout);
        }
        
        void closeButtonPressed() override
        {
            printf("DEBUG: closeButtonPressed()\n");
            fflush(stdout);
            if (auto* mc = dynamic_cast<MainComponent*>(getContentComponent()))
                mc->requestQuit();
            else
                juce::JUCEApplication::getInstance()->systemRequestedQuit();
        }
        
    private:
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MainWindow)
    };
    
    JaibaLookAndFeel themeLaf;
    std::unique_ptr<MainWindow> mainWindow;
};

START_JUCE_APPLICATION(SamplerApplication)