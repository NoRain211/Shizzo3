// SPDX-License-Identifier: GPL-3.0-or-later
/* The Direct3D 11 presenter's screenshots, included inside its anonymous
   namespace. */
#ifndef DOA3_RECOMP_D3D_SCREENSHOT_D3D11_H
#define DOA3_RECOMP_D3D_SCREENSHOT_D3D11_H

// Saves the game's frame before the overlay and any fitting bars, through a
// CPU-readable copy. Only a requested screenshot pays for the wait.
void saveScreenshot(RecompD3dPresenter *presenter, ID3D11RenderTargetView *source)
{
    ID3D11Texture2D *back_buffer = nullptr;
    if (source != nullptr) {
        ID3D11Resource *frame = nullptr;
        source->GetResource(&frame);
        frame->QueryInterface(IID_PPV_ARGS(&back_buffer));
        releaseCom(frame);
    } else {
        presenter->swap_chain->GetBuffer(0u, IID_PPV_ARGS(&back_buffer));
    }
    bool saved = false;
    if (back_buffer == nullptr) {
        recomp_screenshot_failed("could not read the back buffer");
        return;
    }
    D3D11_TEXTURE2D_DESC desc{};
    back_buffer->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0u;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0u;
    ID3D11Texture2D *staging = nullptr;
    if (desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM && desc.SampleDesc.Count == 1u &&
        SUCCEEDED(presenter->device->CreateTexture2D(&desc, nullptr, &staging))) {
        presenter->context->CopyResource(staging, back_buffer);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(presenter->context->Map(staging, 0u, D3D11_MAP_READ, 0u, &mapped))) {
            recomp_screenshot_save(static_cast<const uint8_t *>(mapped.pData),
                desc.Width, desc.Height, mapped.RowPitch);
            saved = true;
            presenter->context->Unmap(staging, 0u);
        }
    }
    if (!saved) recomp_screenshot_failed("could not read the back buffer");
    releaseCom(staging);
    releaseCom(back_buffer);
}

#endif
