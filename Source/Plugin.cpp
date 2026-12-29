#include <juce_audio_utils/juce_audio_utils.h>
#include <cmath>
#include <vector>

using APVTS = juce::AudioProcessorValueTreeState;

struct Preset { const char* nombre; int escala; float velocidad, cantidad, mezcla; };
// escala: 0 cromatica, 1 mayor, 2 menor, 3 menor armonica, 4 pentatonica menor
static const Preset presets[] = {
    { "Trap duro",  2,   0.0f, 100, 100 },
    { "Drill",      3,   8.0f, 100, 100 },
    { "Hip hop",    4,  40.0f,  85,  90 },
    { "Reggaeton",  2,  20.0f,  95, 100 },
    { "R&B",        2,  70.0f,  80, 100 },
    { "Pop",        1,  35.0f,  90, 100 },
    { "Natural",    0, 120.0f,  60, 100 }
};

class AutoTrap : public juce::AudioProcessor
{
public:
    APVTS params { *this, nullptr, "estado", crearParametros() };

    AutoTrap() : AudioProcessor (BusesProperties()
        .withInput ("Entrada", juce::AudioChannelSet::stereo(), true)
        .withOutput ("Salida", juce::AudioChannelSet::stereo(), true)) {}

    static APVTS::ParameterLayout crearParametros()
    {
        APVTS::ParameterLayout l;
        l.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "tono", 1 }, "Tono",
            juce::StringArray { "Do", "Do#", "Re", "Re#", "Mi", "Fa", "Fa#", "Sol", "Sol#", "La", "La#", "Si" }, 0));
        l.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { "escala", 1 }, "Escala",
            juce::StringArray { "Cromatica", "Mayor", "Menor", "Menor armonica", "Pentatonica menor" }, 2));
        auto num = [&l] (const char* id, const char* nombre, float max, float def)
        {
            l.add (std::make_unique<juce::AudioParameterFloat> (juce::ParameterID { id, 1 }, nombre,
                juce::NormalisableRange<float> (0.0f, max, 1.0f), def));
        };
        num ("velocidad", "Velocidad (ms)", 200, 0);
        num ("cantidad", "Cantidad (%)", 100, 100);
        num ("mezcla", "Mezcla (%)", 100, 100);
        return l;
    }

    void prepareToPlay (double sr, int) override
    {
        rate = sr;
        analisis.assign ((size_t) (sr * 0.045), 0.0f);
        diff.assign ((size_t) (sr / 70.0) + 2, 0.0f);
        for (auto& d : delay) d.assign (8192, 0.0f);
        pos = llenos = 0;
        periodo = ventana = objetivoVentana = (float) (sr / 200.0);
        fase = correccion = objetivo = 0.0f;
    }

    void releaseResources() override {}

    bool isBusesLayoutSupported (const BusesLayout& b) const override
    {
        auto out = b.getMainOutputChannelSet();
        return out == b.getMainInputChannelSet()
            && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
    }

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        juce::ScopedNoDenormals nd;
        const int canales = juce::jmin (2, buffer.getNumChannels());
        const float vel = *params.getRawParameterValue ("velocidad") * 0.001f;
        const float cant = *params.getRawParameterValue ("cantidad") * 0.01f;
        const float mezcla = *params.getRawParameterValue ("mezcla") * 0.01f;
        const float suavizado = vel <= 0.0f ? 0.02f : 1.0f - std::exp (-1.0f / (vel * (float) rate));
        const int mask = 8191;

        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            float mono = 0.0f;
            for (int c = 0; c < canales; ++c) mono += buffer.getSample (c, i) / (float) canales;

            analisis[(size_t) llenos++] = mono;
            if (llenos == (int) analisis.size())
            {
                detectar();
                // conserva el final para que el siguiente analisis se solape
                const int salto = 512;
                std::copy (analisis.begin() + salto, analisis.end(), analisis.begin());
                llenos -= salto;
            }

            correccion += (objetivo - correccion) * suavizado;
            const float ratio = std::pow (2.0f, correccion * cant / 12.0f);
            ventana += (objetivoVentana - ventana) * 0.001f;

            fase += (1.0f - ratio) / ventana;
            fase -= std::floor (fase);

            for (int c = 0; c < canales; ++c)
            {
                const float seco = buffer.getSample (c, i);
                delay[c][(size_t) pos] = seco;
                float mojado = 0.0f;

                for (int toma = 0; toma < 2; ++toma)
                {
                    float p = fase + 0.5f * (float) toma;
                    p -= std::floor (p);
                    const float lectura = (float) pos - (p * ventana + 2.0f) + 8192.0f;
                    const int a = (int) lectura;
                    const float f = lectura - (float) a;
                    const float s = delay[c][(size_t) (a & mask)] * (1.0f - f)
                                  + delay[c][(size_t) ((a + 1) & mask)] * f;
                    const float g = std::sin (juce::MathConstants<float>::pi * p);
                    mojado += s * g * g;
                }

                buffer.setSample (c, i, seco + (mojado - seco) * mezcla);
            }
            pos = (pos + 1) & mask;
        }
    }

    // Deteccion de tono con el metodo YIN
    void detectar()
    {
        const int maxT = (int) diff.size() - 1;
        const int minT = (int) (rate / 1000.0);
        const int n = (int) analisis.size() - maxT;
        float energia = 0.0f;
        for (int i = 0; i < n; ++i) energia += analisis[(size_t) i] * analisis[(size_t) i];
        if (energia / (float) n < 1.0e-5f) { objetivo = 0.0f; return; }

        float suma = 0.0f;
        diff[0] = 1.0f;
        for (int t = 1; t <= maxT; ++t)
        {
            float d = 0.0f;
            for (int i = 0; i < n; ++i)
            {
                const float x = analisis[(size_t) i] - analisis[(size_t) (i + t)];
                d += x * x;
            }
            suma += d;
            diff[(size_t) t] = suma > 0.0f ? d * (float) t / suma : 1.0f;
        }

        for (int t = juce::jmax (2, minT); t < maxT; ++t)
        {
            if (diff[(size_t) t] >= 0.15f) continue;
            while (t + 1 < maxT && diff[(size_t) t + 1] < diff[(size_t) t]) ++t;

            const float a = diff[(size_t) t - 1], b = diff[(size_t) t], c = diff[(size_t) t + 1];
            const float den = a - 2.0f * b + c;
            periodo = (float) t + (std::abs (den) > 1.0e-9f ? 0.5f * (a - c) / den : 0.0f);
            objetivoVentana = periodo * 2.0f;

            const float nota = 69.0f + 12.0f * std::log2 ((float) rate / periodo / 440.0f);
            objetivo = notaCercana (nota) - nota;
            return;
        }
        objetivo = 0.0f; // consonantes y ruido no se corrigen
    }

    float notaCercana (float nota) const
    {
        static const int mascaras[] = { 0xFFF, 0xAB5, 0x5AD, 0x9AD, 0x4A9 };
        const int tono = (int) *params.getRawParameterValue ("tono");
        const int escala = (int) *params.getRawParameterValue ("escala");
        float mejor = nota, distancia = 100.0f;
        const int base = (int) std::floor (nota);
        for (int m = base - 3; m <= base + 4; ++m)
        {
            const int grado = ((m - tono) % 12 + 12) % 12;
            if ((mascaras[escala] >> grado) & 1)
                if (std::abs ((float) m - nota) < distancia) { distancia = std::abs ((float) m - nota); mejor = (float) m; }
        }
        return mejor;
    }

    void aplicar (const Preset& p)
    {
        auto poner = [this] (const char* id, float v)
        {
            auto* par = params.getParameter (id);
            par->setValueNotifyingHost (par->convertTo0to1 (v));
        };
        poner ("escala", (float) p.escala);
        poner ("velocidad", p.velocidad);
        poner ("cantidad", p.cantidad);
        poner ("mezcla", p.mezcla);
    }

    void getStateInformation (juce::MemoryBlock& dest) override
    {
        if (auto xml = params.copyState().createXml()) copyXmlToBinary (*xml, dest);
    }
    void setStateInformation (const void* data, int size) override
    {
        if (auto xml = getXmlFromBinary (data, size)) params.replaceState (juce::ValueTree::fromXml (*xml));
    }

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "AutoTrap"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

private:
    std::vector<float> analisis, diff, delay[2];
    double rate = 44100.0;
    int pos = 0, llenos = 0;
    float periodo = 220, ventana = 440, objetivoVentana = 440, fase = 0, correccion = 0, objetivo = 0;
};

class Panel : public juce::AudioProcessorEditor
{
public:
    explicit Panel (AutoTrap& p) : AudioProcessorEditor (p), proc (p)
    {
        int i = 1;
        for (auto& pr : presets) preset.addItem (pr.nombre, i++);
        preset.setTextWhenNothingSelected ("Elegi un genero");
        preset.onChange = [this] { if (preset.getSelectedId() > 0) proc.aplicar (presets[preset.getSelectedId() - 1]); };
        addAndMakeVisible (preset);

        combo (tono, "tono", tonoA);
        combo (escala, "escala", escalaA);

        const char* ids[] = { "velocidad", "cantidad", "mezcla" };
        for (int k = 0; k < 3; ++k)
        {
            perillas[k].setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
            perillas[k].setTextBoxStyle (juce::Slider::TextBoxBelow, false, 70, 20);
            addAndMakeVisible (perillas[k]);
            uniones[k] = std::make_unique<APVTS::SliderAttachment> (proc.params, ids[k], perillas[k]);
        }
        setSize (420, 300);
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (juce::Colour (0xff231a38));
        g.setColour (juce::Colours::white);
        g.setFont (26.0f);
        g.drawText ("AutoTrap", 20, 10, 200, 34, juce::Justification::centredLeft);
        g.setFont (15.0f);
        g.drawText ("Genero", 20, 55, 90, 28, juce::Justification::centredLeft);
        g.drawText ("Tono / escala", 20, 95, 100, 28, juce::Justification::centredLeft);
        const char* t[] = { "Velocidad (ms)", "Cantidad (%)", "Mezcla (%)" };
        for (int k = 0; k < 3; ++k) g.drawText (t[k], 15 + k * 130, 145, 130, 20, juce::Justification::centred);
    }

    void resized() override
    {
        preset.setBounds (125, 55, 275, 28);
        tono.setBounds (125, 95, 85, 28);
        escala.setBounds (220, 95, 180, 28);
        for (int k = 0; k < 3; ++k) perillas[k].setBounds (15 + k * 130, 170, 130, 115);
    }

private:
    void combo (juce::ComboBox& c, const char* id, std::unique_ptr<APVTS::ComboBoxAttachment>& a)
    {
        auto* par = dynamic_cast<juce::AudioParameterChoice*> (proc.params.getParameter (id));
        c.addItemList (par->choices, 1);
        addAndMakeVisible (c);
        a = std::make_unique<APVTS::ComboBoxAttachment> (proc.params, id, c);
    }

    AutoTrap& proc;
    juce::ComboBox preset, tono, escala;
    juce::Slider perillas[3];
    std::unique_ptr<APVTS::ComboBoxAttachment> tonoA, escalaA;
    std::unique_ptr<APVTS::SliderAttachment> uniones[3];
};

juce::AudioProcessorEditor* AutoTrap::createEditor() { return new Panel (*this); }
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new AutoTrap(); }
