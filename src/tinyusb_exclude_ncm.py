# Leaves the USB network (NCM) class driver of the TinyUSB library out of the build.
#
# arduino-pico 6.x builds with CFG_TUD_NCM enabled in its tusb_config.h and
# provides weak stub netd_*() functions in cores/rp2040/sdkoverride/ncm_device.c,
# so that the NCM driver is only linked when a network library provides it.
# The TinyUSB library compiles its own ncm_device.c, which the linker picks
# instead of the stubs, and which requires tud_network_recv_cb() and
# tud_network_xmit_cb() from a network stack that ZuluIDE does not have.
#
# Run as a pre: script so that the library builders see the middleware.

Import("env")

def skip_ncm_device(env, node):
    print("Excluding TinyUSB NCM class driver from build: %s" % node.srcnode().get_path())
    return None

env.AddBuildMiddleware(skip_ncm_device, "*TinyUSB*ncm_device.c")
