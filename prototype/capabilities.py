"""The device capability table SpringBoard publishes as the "GSCapabilities" shared memory object.

GraphicsServices (GSSystemHasCapability, GSSystemCopyCapability, the main screen metrics) reads
a length-prefixed XML property list from it, retrying for half a second each time it is missing, so without it
every capability question costs half a second and answers "no". These are an iPhone 5's."""
import plistlib

IPHONE5 = {
    'DeviceClassNumber': 1,
    'device-name': 'iPhone',
    'device-name-localized': 'iPhone',
    'marketing-name': 'iPhone 5',
    'main-screen-width': 640,
    'main-screen-height': 1136,
    'main-screen-scale': 2.0,
    'main-screen-orientation': 0.0,
    'screen-dimensions': {'main-screen-width': 640, 'main-screen-height': 1136,
                          'main-screen-scale': 2.0, 'main-screen-orientation': 0.0},
    'armv6': True, 'armv7': True, 'armv7s': True,
    'opengles-1': True, 'opengles-2': True,
    'accelerometer': True, 'gyroscope': True, 'magnetometer': True,
    'ambient-light-sensor': True, 'proximity-sensor': True,
    'still-camera': True, 'video-camera': True, 'auto-focus-camera': True, 'camera-flash': True,
    'front-facing-camera': True, 'rear-facing-camera': True, 'hd-video-capture': True,
    'hdr-image-capture': True,
    'microphone': True, 'wifi': True, 'bluetooth': True, 'bluetooth-le': True, 'peer-peer': True,
    'gps': True, 'location-services': True, 'telephony': True, 'any-telephony': True,
    'contains-cellular-radio': True, 'cellular-data': True, 'sms': True, 'lte-device': True,
    'multitasking': True, 'multitasking-gestures': False, 'ringer-switch': True,
    'volume-buttons': True, 'piezo-clicker': False, 'display-mirroring': True,
    'io-surface-backed-images': True, 'h264-encoder': True, 'encode-aac': True,
    'international-settings': True, 'photo-stream': True, 'location-reminders': True,
    'personal-hotspot': True, 'siri-gesture': True, 'assistant': True,
    'hardware-keyboard': False, 'apple-internal-install': False,
}


# An iPad 2 (Wi-Fi), for apps made only for the iPad: a 768x1024 screen at 1x, no phone.
IPAD2 = dict(IPHONE5, **{
    'DeviceClassNumber': 3,
    'device-name': 'iPad',
    'device-name-localized': 'iPad',
    'marketing-name': 'iPad 2',
    'main-screen-width': 768,
    'main-screen-height': 1024,
    'main-screen-scale': 1.0,
    'screen-dimensions': {'main-screen-width': 768, 'main-screen-height': 1024,
                          'main-screen-scale': 1.0, 'main-screen-orientation': 0.0},
    'armv7s': False, 'ambient-light-sensor': False, 'proximity-sensor': False,
    'camera-flash': False, 'auto-focus-camera': False, 'hdr-image-capture': False,
    'gps': False, 'telephony': False, 'any-telephony': False, 'contains-cellular-radio': False,
    'cellular-data': False, 'sms': False, 'lte-device': False, 'ringer-switch': False,
    'piezo-clicker': False, 'personal-hotspot': False, 'siri-gesture': False, 'assistant': False,
    'multitasking-gestures': True,
})


def plist_bytes(tall=True, ipad=False):
    """The object's contents: a 32-bit length, then that many bytes of XML property list.
    tall=False: the 640x960 screen an iPhone 5 shows an app made before it. ipad=True: an
    iPad 2's table, for an app made only for the iPad."""
    import struct
    caps = dict(IPAD2 if ipad else IPHONE5)
    if not tall and not ipad:
        caps['main-screen-height'] = 960
        caps['screen-dimensions'] = dict(caps['screen-dimensions'], **{'main-screen-height': 960})
    xml = plistlib.dumps(caps, fmt=plistlib.FMT_XML)
    return struct.pack('<I', len(xml)) + xml
