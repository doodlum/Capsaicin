// LazyGI for Capsaicin. Released under the same MIT terms as Capsaicin.
#include "atmosphere/atmosphere.h"
#include "auto_exposure/auto_exposure.h"
#include "bloom/bloom.h"
#include "combine/combine.h"
#include "fsr/fsr.h"
#include "lazy_gi/lazy_gi.h"
#include "lens/lens.h"
#include "renderer.h"
#include "skybox/skybox.h"
#include "tone_mapping/tone_mapping.h"
#include "visibility_buffer/visibility_buffer.h"

namespace Capsaicin
{
/** The LazyGI renderer: GI-1's chain, with LazyGI for the lighting. */
class LazyGIRenderer final
    : public Renderer
    , RendererFactory::Registrar<LazyGIRenderer>
{
public:
    static constexpr std::string_view Name = "LazyGI";

    LazyGIRenderer() noexcept // NOLINT(modernize-use-equals-default, hicpp-use-equals-default)
    {}

    std::vector<std::unique_ptr<RenderTechnique>> setupRenderTechniques(
        [[maybe_unused]] RenderOptionList const &renderOptions) noexcept override
    {
        std::vector<std::unique_ptr<RenderTechnique>> render_techniques;
        render_techniques.emplace_back(std::make_unique<VisibilityBuffer>());
        render_techniques.emplace_back(std::make_unique<LazyGI>());
        render_techniques.emplace_back(std::make_unique<Atmosphere>());
        render_techniques.emplace_back(std::make_unique<Skybox>());
        render_techniques.emplace_back(std::make_unique<Combine>());
        render_techniques.emplace_back(std::make_unique<FSR>());
        render_techniques.emplace_back(std::make_unique<AutoExposure>());
        render_techniques.emplace_back(std::make_unique<Bloom>());
        render_techniques.emplace_back(std::make_unique<ToneMapping>());
        render_techniques.emplace_back(std::make_unique<Lens>());
        return render_techniques;
    }
};
} // namespace Capsaicin
