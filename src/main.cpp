/**
 * Program      CYD_InternetRadio.cpp
 *
 * Author       2024-12-08 Charles Geiser (https://www.dodeka.ch)
 *              2025-05-05 Updated to work again with the modified
 *                         AudioTools and ESP32AsyncWebserver libraries
 *              2026-06-29 platformio.ini and source code adapted to use
 *                - ESP-IDF 5.5.4
 *                - Arduino Framework 3.3.8
 *                - LovyanGFX @ 1.2.24
 *                - ESPAsyncWebServer @ 3.11.2
 *                - audio-tools @ 1.2.5+sha.fb0e745
 *                - libhelix @ 0.9.4+sha.7d0444c
 *                - Toolkit @ 1.0.1
 *                - UiComponents @ 1.0.0
 *
 * Purpose      The program shows how to use some functions of the versatile
 *              AudioTools library by Phil Schatzmann and how to realize an
 *              internet radio with touch screen operation.
 *
 *              The initial WiFi connection is established either using
 *              the pre-programmed SSID and password, or - if this fails -
 *              via a mobile phone using “AutoConnectAP” and by visiting
 *              the website 192.168.4.1.
 *
 * Board        ESP32-2432S028R aka CYD or Cheap Yellow Display with ST7789 display
 *
 * Remarks      The built-in 8-bit DAC on GPIO26 feeds the CYD's onboard mono
 *              amplifier and speaker connector. GPIO25 remains available for
 *              the touch clock.
 *
 *              To display metadata with correct german "Umlaute" we must
 *              supply a font with a coding range from 32 to 255. For this
 *              purpose, we can convert the ttf font Calibri or any other
 *              with the fontconvert tool and include the resulting header file.
 *
 *              fontconvert c:\windows\fonts\calibri.ttf 12 32 255 > Calibri12pt8b.h
 *
 * Caveats      ☢️ The touchpad and SD card are wired on the circuit board in such
 *              a way that they cannot be used simultaneously. Therefore, the
 *              touchpad function must be interrupted in order to activate the
 *              SD card and take a screenshot. Afterwards, the SD card is
 *              deactivated and the touchpad is put back into operation.
 *
 *              👉 The new AudioTools library needs arduino framework 3.x.y
 *
 * Wiring       Connect a 4-8 ohm speaker to the CYD's speaker connector.
 *              The amplifier output is bridge-tied; neither speaker terminal
 *              should be connected to GND.
 *
 * References   https://github.com/pschatzmann
 *              https://github.com/pschatzmann/arduino-audio-tools
 *              https://github.com/pschatzmann/arduino-audio-tools/wiki/Volume-Control
 *
 *              How to convert ttf fonts see:
 *              https://www.youtube.com/watch?v=L8MmTISmwZ8
 *              https://github.com/KrisKasprzak/FontConvert/blob/main/FontConvert.zip
 *              http://oleddisplay.squix.ch/
 */
#include <AudioTools.h>
#include <AudioTools/AudioCodecs/CodecMP3Helix.h>
#include <algorithm>
#include <cstring>
#include <vector>
#include <SD.h>
#include "AudioTools/Disk/AudioSourceURL.h"
#include "AudioTools/Communication/AudioHttp.h"
#include "Toolkit.h"
#include "UiComponents.h"
#include "Calibri8pt8b.h"
#include "Calibri12pt8b.h"

/** CYD rotation definitions. The origin is always upper left corner
o-------------.    o---|¨|--.    o-------------.    o--------.
|  LANDSCAPE  |    |        |   -|  LANDSCAPE  |    |        |
|  USB RIGHT  |-   |PORTRAIT|   -|  USB LEFT   |    |PORTRAIT|
|             |-   | USB UP |    |             |    |USB DOWN|
'-------------'    |        |    '-------------'    |        |
                   |        |                       |        |
                   '--------'                       '--|_|---'
*/
enum class ROTATION
{
  LANDSCAPE_USB_RIGHT,
  PORTRAIT_USB_UP,
  LANDSCAPE_USB_LEFT,
  PORTRAIT_USB_DOWN
};

const char  NTP_SERVER_POOL[] = "ch.pool.ntp.org";
const char* timeZone          = MEZ_MESZ;
const char  hostname[]        = "CYD-RADIO";
const char  ssid[]            = "your_ssid";     // Replace with your actual WiFi ssid
const char  password[]        = "your_password"; // Replace with your actual WiFi password

constexpr float MAX_VOLUME_MULTIPLIER = 1.50f;

class DacVolumeControl : public VolumeControl
{
public:
  float getVolumeFactor(float volume) override
  {
    return limit(volume) * MAX_VOLUME_MULTIPLIER;
  }
};

DacVolumeControl dacVolumeControl;

const char autoConnectPrompt[] = R"(

 When not connecting...

 Connect your mobile to the
 access point 'AutoConnectAP'
 and enter your WLAN 
 credentials on the webpage 
 http://192.168.4.1)";

AsyncWebServer server(80);

AnalogConfig dacConfig;

class RadioICYStream : public ICYStream
{
public:
  using ICYStream::ICYStream;

  void setReadTimeout(int timeoutMs)
  {
    this->url.setTimeout(timeoutMs);
  }
};

RadioICYStream url(1024);
bool           streamStarted = false;
constexpr int  STREAM_READ_TIMEOUT_MS = 3000;
constexpr uint32_t STREAM_STALL_TIMEOUT_MS = 10000;
uint32_t       lastStreamDataAt = 0;
size_t         lastStreamBytesRead = 0;

AnalogAudioStream          dacOutput;
ChannelFormatConverterStream monoOutput(static_cast<Print&>(dacOutput));
VolumeStream               volume(static_cast<Print&>(monoOutput));
EncodedAudioStream         dec(&volume, new MP3DecoderHelix());
StreamCopy                 copier(dec, url);

using Action       = void (&)(LGFX& lcd);
using Radiostation = struct rs
{
    const char* name;
    const char* url;
};

//                    Text       Background  Border      Shadow      Font
UiTheme dateTimeTheme(TFT_GREEN, DARKERGREY, DARKERGREY, DARKERGREY, &fonts::FreeSans12pt7b);

LGFX        lcd;
GFXfont     myFont = fonts::DejaVu18;
SPIClass    sdcardSPI(VSPI); // uncomment this line to take screenshots
Wait        waitDateTime;    // diplay date and time every second
Preferences prefs;           // stores current station and volume

extern GFXfont defaultFont;

constexpr size_t MAX_RADIOSTATIONS = 64;
constexpr size_t MAX_STATIONS_FILE_SIZE = 4096;

const Radiostation defaultRadioStations[] = {
    {"MDR-Klassik", "http://mdr-284350-0.cast.mdr.de/mdr/284350/0/mp3/high/stream.mp3"},
    {"SRF1 AG-SO", "http://stream.srg-ssr.ch/m/regi_ag_so/mp3_128"},
    {"SRF2", "http://stream.srg-ssr.ch/m/drs2/mp3_128"},
    {"SRF3", "http://stream.srg-ssr.ch/m/drs3/mp3_128"},
    {"SRF4 NEWS", "http://stream.srg-ssr.ch/m/drs4news/mp3_128"},
    {"SWISS CLASSIC", "http://stream.srg-ssr.ch/m/rsc_de/mp3_128"},
    {"SWISS JAZZ", "http://stream.srg-ssr.ch/m/rsj/mp3_128"},
    {"Svizra Rumantscha", "http://stream.srg-ssr.ch/m/rr/mp3_128"},
    {"SRF Virus", "http://streaming.swisstxt.ch/m/drsvirus/mp3_128"},
    {"MUSIKWELLE", "http://stream.srg-ssr.ch/m/drsmw/mp3_128"},
    {"BLASMUSIK", "http://stream.bayerwaldradio.com/allesblasmusik"},
    {"Klassik Radio", "http://live.streams.klassikradio.de/klassikradio-deutschland/stream/mp3"},
    {"Radio Classique", "http://radioclassique.ice.infomaniak.ch/radioclassique-high.mp3"},
    {"France Musique", "http://icecast.radiofrance.fr/francemusique-midfi.mp3"},
    {"France Musique Plus", "http://icecast.radiofrance.fr/francemusiqueclassiqueplus-midfi.mp3"},
    {"France Inter Paris (FIP)", "http://icecast.radiofrance.fr/fip-midfi.mp3"},
    {"BR Klassik", "https://dispatcher.rndfnk.com/br/brklassik/live/mp3/mid"},
    {"DLF", "http://st01.dlf.de/dlf/01/128/mp3/stream.mp3"},
    {"WDR", "https://wdr-wdr2-rheinland.icecastssl.wdr.de/wdr/wdr2/rheinland/mp3/128/stream.mp3"},
    {"WDR 1 Live", "http://www.wdr.de/wdrlive/media/einslive.m3u"},
    {"SWR1 BW", "https://liveradio.swr.de/sw282p3/swr1bw/"},
    {"SWR2", "https://liveradio.swr.de/sw282p3/swr2/"},
    {"SWR3", "https://liveradio.swr.de/sw282p3/swr3/"},
    {"SWR4 BW", "https://liveradio.swr.de/sw282p3/swr4bw/"},
    {"Blues Mobile", "https://strm112.1.fm/blues_mobile_mp3"},
    {"Jazz MMX", "http://jazz.streamr.ru/jazz-64.mp3"},
    {"HIT Radio FFH MP3", "http://mp3.ffh.de/radioffh/hqlivestream.mp3"},
    {"Capital London", "http://vis.media-ice.musicradio.com/CapitalMP3"},
    {"ORF", "https://orf-live.ors-shoutcast.at/vbg-q1a"},
    {"Beatles Radio", "http://www.beatlesradio.com:8000/stream/1/"},
};
Radiostation radioStation[MAX_RADIOSTATIONS];
char         stationFileBuffer[MAX_STATIONS_FILE_SIZE + 1];
int          nbrRadiostations = 0;
int          currentStation   = 5;    // preselected station
float        currentVolume    = 1.0; // initial loudness

// Forward declaration of functions
void setDefaultRadioStations();
void loadRadioStations();
void firstStation();
void lastStation();
void nextStation();
void prevStation();
void showCurrent();
void cbShowMetaData(MetaDataType info, const char* str, int len);

class UiPanelTitle : public UiPanel
{
  public:
    UiPanelTitle(LGFX& lcd, int x, int y, int w, int h, int bgColor, bool hidden = true)
        : UiPanel(lcd, x, y, w, h, bgColor, hidden)
    {
      if (!_hidden)
      {
        show();
      }
    }

    void show()
    {
      UiPanel::show();
      _lcd.setTextDatum(textdatum_t::middle_left);
      panelText(8, 20, "Web Radio", TFT_MAROON, fonts::DejaVu24);
      _lcd.setTextDatum(textdatum_t::middle_right);
      panelText(_w - 5, 20, "IP: " + _ipAddress, TFT_MAROON, Calibri8pt8b);
      _lcd.setTextDatum(textdatum_t::middle_left);
    }

    void setIPAddress(const String& ipAddress)
    {
      _ipAddress = ipAddress;
      show();
    }

  private:
    String _ipAddress;
};

class UiPanelDateTime : public UiPanel
{
  public:
    UiPanelDateTime(LGFX& lcd, int x, int y, int w, int h, int bgColor, bool hidden = true)
        : UiPanel(lcd, x, y, w, h, bgColor, hidden)
    {
      if (!_hidden)
      {
        show();
      }
    }

    void updateDateTime();

    void show()
    {
      UiPanel::show();
      for (int i = 0; i < _btns.size(); i++)
      {
        _btns.at(i)->draw();
      }
    }

  private:
    UiButton* _theTime = new UiButton(this, _x + 8, _y + 2, 94, 24, dateTimeTheme, "");
    UiButton* _theDate = new UiButton(this, _x + 190, _y + 2, 122, 24, dateTimeTheme, "");

    std::vector<UiButton*> _btns = {_theTime, _theDate};
};

class UiPanelMetaData : public UiPanel
{
  public:
    UiPanelMetaData(LGFX& lcd, int x, int y, int w, int h, int bgColor, bool hidden = true)
        : UiPanel(lcd, x, y, w, h, bgColor, hidden)
    {
      if (!_hidden)
      {
        show();
        panelText(5, 18, "Composer", TFT_MAROON, Calibri12pt8b);
        panelText(5, 38, "Opus", TFT_MAROON, Calibri8pt8b);
      }
    }
};

class UiPanelRadio : public UiPanel
{
  public:
    UiPanelRadio(LGFX& lcd, int x, int y, int w, int h, int bgColor, bool hidden = true)
        : UiPanel(lcd, x, y, w, h, bgColor, hidden)
    {
      if (!_hidden)
      {
        show();
      }
    }

    void show()
    {
      UiPanel::show();
      for (int i = 0; i < _btns.size(); i++)
      {
        _btns.at(i)->draw();
      }
    }

    void                   handleKeys(int x, int y);
    std::vector<UiButton*> getButtons()
    {
      return _btns;
    }

  private:
    int        D         = 5; // distance from the left panel side
    int        d         = 4; // distance between buttons
    UiButton*  _station  = new UiButton(this, _x + D, _y + 10, 40, 26, defaultTheme, "", "");
    UiHslider* _volume   = new UiHslider(this, _x + D + 1 * d + 65, _y + 60, 155, 8, TFT_GOLD, "Volume");
    UiButton*  _recall   = new UiButton(this, _x + D, _y + 50, 60, 26, "recall");
    UiButton*  _store    = new UiButton(this, _x + D, _y + 90, 60, 26, "store");
    UiButton*  _first    = new UiButton(this, _x + 2 * D + 1 * d + 60, _y + 90, 40, 26, "<<", "");
    UiButton*  _previous = new UiButton(this, _x + 2 * D + 2 * d + 100, _y + 90, 32, 26, "<", "");
    UiButton*  _next     = new UiButton(this, _x + 2 * D + 3 * d + 133, _y + 90, 32, 26, ">", "");
    UiButton*  _last     = new UiButton(this, _x + 2 * D + 4 * d + 165, _y + 90, 40, 26, ">>", "Stations");

    std::vector<UiButton*> _btns = {_station, _volume, _first, _previous, _next, _last, _store, _recall};
};

// Declare pointers to the panels and initialize them with nullptr
UiPanelTitle*    panelTitle    = nullptr;
UiPanelDateTime* panelDateTime = nullptr;
UiPanelMetaData* panelMetaData = nullptr;
UiPanelRadio*    panelRadio    = nullptr;

// Declare the static class variable again here in main
std::vector<UiPanel*> UiPanel::panels;

void startPlaying(int station, float loudness)
{
  streamStarted = false;
  dacOutput.config() = dacConfig;
  if (!dacOutput.begin(dacConfig))
  {
    log_e("Failed to start the GPIO26 DAC output");
    return;
  }

  const AudioInfo decodedAudioInfo(
      dacConfig.sample_rate, 2, dacConfig.bits_per_sample);
  if (!monoOutput.begin(decodedAudioInfo, 1))
  {
    log_e("Failed to initialize stereo-to-mono audio conversion");
    dacOutput.end();
    return;
  }

  dec.begin();
  if (!volume.begin(decodedAudioInfo))
  {
    log_e("Failed to initialize audio volume control");
    dec.end();
    monoOutput.end();
    dacOutput.end();
    return;
  }
  volume.setVolumeControl(dacVolumeControl);
  volume.setVolume(loudness);
  UiHslider* s = static_cast<UiHslider*>(panelRadio->getButtons().at(1));
  s->slideToValue(loudness);
  Serial.printf(
      "Starting station %d: %s (%s)\n",
      station,
      radioStation[station].name,
      radioStation[station].url);
  streamStarted = url.begin(radioStation[station].url, "audio/mp3");
  lastStreamBytesRead = url.totalRead();
  lastStreamDataAt = millis();
  if (!streamStarted)
  {
    Serial.printf("Failed to start stream for %s\n", radioStation[station].name);
  }
}

void stopPlaying()
{
  streamStarted = false;
  lastStreamDataAt = 0;
  // panelMetaData->show();
  url.end();
  volume.end();
  dec.end();
  monoOutput.end();
  dacOutput.end();
}

void firstStation()
{
  currentStation = 0;
  stopPlaying();
  startPlaying(currentStation, currentVolume);
  showCurrent();
}

void lastStation()
{
  currentStation = nbrRadiostations - 1;
  stopPlaying();
  startPlaying(currentStation, currentVolume);
  showCurrent();
}

void nextStation()
{
  currentStation++;
  if (currentStation == nbrRadiostations)
    currentStation = 0;
  stopPlaying();
  startPlaying(currentStation, currentVolume);
  showCurrent();
}

void prevStation()
{
  if (currentStation == 0)
    currentStation = nbrRadiostations;
  currentStation--;
  stopPlaying();
  startPlaying(currentStation, currentVolume);
  showCurrent();
}

void storePreference()
{
  prefs.begin("SETTINGS");
  prefs.putInt("STATION", currentStation);
  prefs.putFloat("VOLUME", currentVolume);
  prefs.end();
  log_i("Settings saved to Preferences");
}

void recallPreferences()
{
  prefs.begin("SETTINGS");
  currentStation = prefs.getInt("STATION");
  currentVolume  = prefs.getFloat("VOLUME");
  prefs.end();
  if (currentStation < 0 || currentStation >= nbrRadiostations)
  {
    currentStation = 0;
  }
  log_i("station=%d, volume=%f", currentStation, currentVolume);
  stopPlaying();
  startPlaying(currentStation, currentVolume);
  showCurrent();
  log_i("Settings recalled from Preferences");
}

void showCurrent()
{
  panelRadio->getButtons().at(0)->updateValue(currentStation);
  panelRadio->getButtons().at(0)->clearLabel();
  panelRadio->getButtons().at(0)->setLabel(radioStation[currentStation].name);
  Serial.printf_P(
      PSTR("Current Station: %s --> %s\n"),
      radioStation[currentStation].name,
      radioStation[currentStation].url);
};

char* trimStationField(char* field)
{
  while (*field == ' ' || *field == '\t' || *field == '\r')
  {
    field++;
  }

  char* end = field + strlen(field);
  while (end > field && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r'))
  {
    *--end = '\0';
  }
  return field;
}

void setDefaultRadioStations()
{
  nbrRadiostations = sizeof(defaultRadioStations) / sizeof(defaultRadioStations[0]);
  for (int i = 0; i < nbrRadiostations; i++)
  {
    radioStation[i] = defaultRadioStations[i];
  }
}

void loadRadioStations()
{
  File file = SD.open("/stations.txt", FILE_READ);
  if (!file)
  {
    log_w("Could not open /stations.txt; using built-in stations");
    return;
  }

  size_t fileSize = file.size();
  if (fileSize == 0 || fileSize > MAX_STATIONS_FILE_SIZE)
  {
    file.close();
    log_w("/stations.txt is empty or too large; using built-in stations");
    return;
  }

  size_t bytesRead = file.readBytes(stationFileBuffer, fileSize);
  file.close();
  if (bytesRead != fileSize)
  {
    log_w("Could not read all of /stations.txt; using built-in stations");
    return;
  }
  stationFileBuffer[bytesRead] = '\0';

  nbrRadiostations = 0;
  char* line = stationFileBuffer;
  while (*line != '\0')
  {
    char* nextLine = strchr(line, '\n');
    if (nextLine != nullptr)
    {
      *nextLine = '\0';
    }

    char* entry = trimStationField(line);
    if (*entry != '\0' && *entry != '#')
    {
      char* separator = strchr(entry, '|');
      if (separator == nullptr)
      {
        log_w("Ignoring invalid station entry in /stations.txt");
      }
      else
      {
        *separator = '\0';
        char* name = trimStationField(entry);
        char* url  = trimStationField(separator + 1);
        if (*name == '\0' || !(strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0))
        {
          log_w("Ignoring station with an empty name or unsupported URL in /stations.txt");
        }
        else if (nbrRadiostations == MAX_RADIOSTATIONS)
        {
          setDefaultRadioStations();
          log_w("/stations.txt has too many stations; using built-in stations");
          return;
        }
        else
        {
          radioStation[nbrRadiostations++] = {name, url};
        }
      }
    }

    if (nextLine == nullptr)
    {
      break;
    }
    line = nextLine + 1;
  }

  if (nbrRadiostations == 0)
  {
    setDefaultRadioStations();
    log_w("/stations.txt contains no valid stations; using built-in stations");
    return;
  }
  log_i("Loaded %d radio stations from /stations.txt", nbrRadiostations);
}

/**
 * Save a screenshot to SD card
 */
void takeScreenShot()
{
  tm   rtcTime;
  char buf[48];
  int  bufSize = sizeof(buf);
  getLocalTime(&rtcTime);
  strftime(buf, bufSize, "/Screenshots/Scr%Y%m%d_%H%M%S.bmp", &rtcTime);
  log_i("filename = %s", buf);
  stopPlaying();
  if (!SDCard::initSDCard(sdcardSPI))
  {
    log_e("Could not initialize SD card for screenshot");
  }
  else if (SDCard::saveBmpToSD_24bit(lcd, buf))
  {
    log_i("screenshot %s saved to SD card", buf);
  }
  else
  {
    log_i("saving screenshot failed");
  }
  SD.end();
  sdcardSPI.end();
  startPlaying(currentStation, currentVolume);
}

void cbShowMetaData(MetaDataType info, const char* str, int len)
{
  String txt;
  int    indexDash;
  switch (info)
  {
    case MetaDataType::Title:
      log_i("%s", MetaDataTypeStr[MetaDataType::Title]);
      log_i("%s", str);
      indexDash = String(str).indexOf(" -"); // log_i("index dash = %d", indexDash);
      panelMetaData->show();
      txt = String(str).substring(0, indexDash);
      panelMetaData->panelText(5, 18, txt, TFT_MAROON, Calibri12pt8b);
      txt = String(str).substring(indexDash > 0 ? indexDash + 3 : 0);
      panelMetaData->panelText(5, 38, txt, TFT_MAROON, Calibri8pt8b);
      break;
    case MetaDataType::Artist:
      log_i("%s", MetaDataTypeStr[MetaDataType::Artist]);
      break;
    case MetaDataType::Album:
      log_i("%s", MetaDataTypeStr[MetaDataType::Album]);
      log_i("%s", str);
      break;
    case MetaDataType::Genre:
      log_i("%s", MetaDataTypeStr[MetaDataType::Genre]);
      log_i("%s", str);
      break;
    case MetaDataType::Name:
      log_i("%s", MetaDataTypeStr[MetaDataType::Name]);
      log_i("%s", str);
      break;
    case MetaDataType::Description:
      log_i("%s", MetaDataTypeStr[MetaDataType::Description]);
      log_i("%s", str);
      break;
  }
}

void UiPanelRadio::handleKeys(int x, int y)
{
  UiHslider* slider;
  double     loudness;

  for (int i = 0; i < _btns.size(); i++)
  {
    if (_btns.at(i)->touched(x, y))
    {
      log_i("Key pressed: %d", i);
      switch (i)
      {
        case 0: // station
          takeScreenShot();
          break;

        case 1: // slider
          slider = (UiHslider*) _btns.at(i);
          slider->slideToPosition(x);
          slider->getValue(loudness);
          currentVolume = (float) loudness;
          volume.setVolume(currentVolume);
          break;

        case 2:
          firstStation();
          break;

        case 3:
          prevStation();
          break;

        case 4: // first
          nextStation();
          break;

        case 5: // previous
          lastStation();
          break;

        case 6: // save
          storePreference();
          break;

        case 7: // recall
          recallPreferences();
          break;
      }
      delay(100);
    }
  }
}

void UiPanelDateTime::updateDateTime()
{
  tm   rtcTime;
  char buf[12];
  getLocalTime(&rtcTime);
  strftime(buf, sizeof(buf), "%T", &rtcTime); // hh:mm:ss
  _theTime->updateValue(buf);
  strftime(buf, sizeof(buf), "%F", &rtcTime); // YYYY-MM-DD
  _theDate->updateValue(buf);
}

void printPrefs()
{
  prefs.begin("SETTINGS", true);
  Serial.printf("STATION    %d\n", prefs.getInt("STATION"));
  Serial.printf("VOLUME     %4.2f\n", prefs.getFloat("VOLUME"));
  prefs.end();
}

/**
 * Initialize preferences
 */
void initPrefs()
{
  prefs.begin("SETTINGS");

  if (!prefs.isKey("STATION"))
  {
    prefs.putInt("STATION", 0);
    prefs.putFloat("VOLUME", 1.0);
  }
  else
  {
    currentStation = prefs.getInt("STATION");
    currentVolume  = prefs.getFloat("VOLUME");
  }
  if (currentStation < 0 || currentStation >= nbrRadiostations)
  {
    currentStation = 0;
  }
  prefs.end();
  log_n("==> done");
}

/**
 * Initialize audio output and start playing
 */
void initAudio()
{
  AudioLogger::instance().begin(Serial, AudioLogger::Error);
  url.setReadTimeout(STREAM_READ_TIMEOUT_MS);
  url.setMetadataCallback(cbShowMetaData);

  dacConfig = dacOutput.defaultConfig(TX_MODE);
  dacConfig.channels = 1;
  dacConfig.dac_mono_channel = DAC_CHANNEL_MASK_CH1;
  // The APLL introduces audible static on the built-in DAC.
  dacConfig.use_apll = false;
  dacOutput.config() = dacConfig;
  monoOutput.addNotifyAudioChange(dacOutput);
  dec.decoder().addNotifyAudioChange(monoOutput);
  startPlaying(currentStation, currentVolume);
  log_i("==> done");
}

void initPanels()
{
  // Create the panels and showm them ( argument hidden is set to false)
  panelTitle    = new UiPanelTitle(lcd, 0, 0, lcd.width(), 35, TFT_GOLD, false);
  panelDateTime = new UiPanelDateTime(lcd, 0, 35, lcd.width(), 30, DARKERGREY, false);
  panelMetaData = new UiPanelMetaData(lcd, 0, 65, lcd.width(), 50, TFT_SILVER, false);
  panelRadio    = new UiPanelRadio(lcd, 0, 115, lcd.width(), lcd.height() - 115, TFT_MAROON, false);

  // Initialize the static class variable with all panels
  UiPanel::panels = {panelTitle, panelDateTime, panelMetaData, panelRadio};

  panelRadio->getButtons().at(0)->updateValue(currentStation);
  panelRadio->getButtons().at(0)->setLabel(radioStation[currentStation].name);
  UiHslider* s = reinterpret_cast<UiHslider*>(panelRadio->getButtons().at(1));
  s->setRange(0.0, 1.0);
  s->slideToValue(currentVolume);
}

/**
 * Reads the XPT2046 over software SPI and maps its coordinates to the display.
 */
void initTouchPolling()
{
  pinMode(TP_SCLK, OUTPUT);
  pinMode(TP_MOSI, OUTPUT);
  pinMode(TP_MISO, INPUT);
  pinMode(TP_CS, OUTPUT);
  pinMode(TP_IRQ, INPUT);
  digitalWrite(TP_CS, HIGH);
  digitalWrite(TP_SCLK, LOW);
}

uint16_t readTouchChannel(uint8_t command)
{
  digitalWrite(TP_CS, LOW);
  for (int bit = 7; bit >= 0; --bit)
  {
    digitalWrite(TP_MOSI, (command >> bit) & 1);
    delayMicroseconds(1);
    digitalWrite(TP_SCLK, HIGH);
    delayMicroseconds(1);
    digitalWrite(TP_SCLK, LOW);
  }

  uint16_t value = 0;
  for (int bit = 0; bit < 16; ++bit)
  {
    digitalWrite(TP_SCLK, HIGH);
    delayMicroseconds(1);
    value = (value << 1) | digitalRead(TP_MISO);
    digitalWrite(TP_SCLK, LOW);
    delayMicroseconds(1);
  }
  digitalWrite(TP_CS, HIGH);
  return (value >> 3) & 0x0FFF;
}

uint16_t readTouchMedian(uint8_t command)
{
  uint16_t a = readTouchChannel(command);
  uint16_t b = readTouchChannel(command);
  uint16_t c = readTouchChannel(command);
  if (a > b)
    std::swap(a, b);
  if (b > c)
    std::swap(b, c);
  if (a > b)
    std::swap(a, b);
  return b;
}

bool getMappedTouch(LGFX& lcd, int& x, int& y)
{
  static uint32_t lastInvalidSampleLog = 0;
  uint32_t now = millis();
  uint8_t  rot = lcd.getRotation();
  if (digitalRead(TP_IRQ) != LOW)
  {
    return false;
  }

  uint16_t rawX = readTouchMedian(0xD0);
  uint16_t rawY = readTouchMedian(0x90);
  if (rawX <= 128 || rawX > 3968 || rawY <= 128 || rawY > 3968)
  {
    if (now - lastInvalidSampleLog >= 1000)
    {
      Serial.printf("Touch IRQ=LOW but invalid raw sample=(%u,%u)\n", rawX, rawY);
      lastInvalidSampleLog = now;
    }
    return false;
  }

  lgfx::touch_point_t touchPoint;
  touchPoint.x = rawX;
  touchPoint.y = rawY;
  lcd.convertRawXY(&touchPoint, 1);
  int x0 = touchPoint.x;
  int y0 = touchPoint.y;
  if (rot == 1 || rot == 3)
  {
    x = map(x0, lcd.width(), 0, 0, lcd.width());
    y = map(y0, lcd.height(), 0, 0, lcd.height());
  }
  else
  {
    x = x0;
    y = y0;
  }

  Serial.printf(
      "Touch sample: IRQ=LOW raw=(%u,%u), converted=(%d,%d), app=(%d,%d), rotation=%u\n",
      static_cast<unsigned>(rawX),
      static_cast<unsigned>(rawY),
      x0,
      y0,
      x,
      y,
      static_cast<unsigned>(rot));
  return true;
}

void setup()
{
  Serial.begin(115200);
  Serial.println("Touch debug active at 115200 baud.");

  lcd.init();
  lcd.setRotation((uint8_t) ROTATION::LANDSCAPE_USB_RIGHT);

  bool connected = InitWiFi::initWiFi(ssid, password, hostname); // Try connecting with given WiFi credentials
  if (connected)
  {
    log_i("Connected with predefined ssid/password: %s/%s\n", ssid, password);
  }
  else
  {
    log_i("Connecting to WiFi with predefined ssid/password failed: %s/%s", ssid, password);
    log_i("%s", autoConnectPrompt);
    lcd.setTextColor(TFT_WHITE, TFT_BLACK);
    lcd.setTextDatum(textdatum_t::middle_center);
    lcd.setFont(&fonts::DejaVu18);
    lcd.printf(autoConnectPrompt, lcd.width() / 2, 20);
    SDCard::saveBmpToSD_16bit(lcd, "/prompt_autoconnect.bmp");
    InitWiFi::initESP32AutoConnect(hostname); // Autoconnect or ask for credentials on mobile phone
    InitWiFi::printNearbyNetworks();
    InitWiFi::printConnectionDetails();
    lcd.clear();
  }

  server.on(
      "/",
      HTTP_GET,
      [](AsyncWebServerRequest* request) { request->send(200, "text/plain", "CYD Web Radio server is running"); });
  server.onNotFound([](AsyncWebServerRequest* request) { request->send(404, "text/plain", "Not found"); });
  server.begin();
  Serial.printf("Web server listening at http://%s/\n", WiFi.localIP().toString().c_str());

  setDefaultRadioStations();
  if (SDCard::initSDCard(sdcardSPI))
  {
    SDCard::printSDCardInfo();
    SDCard::listFiles(SD.open("/"));
    loadRadioStations();
    SD.end();
  }
  else
  {
    log_w("SD card unavailable; using built-in stations");
  }
  sdcardSPI.end(); // stop SPI bus for SD card to free the SPI bus for the touchpad

  initPrefs();  // initialize volume and station from Preferences
  printPrefs(); // print current station and volume to serial monitor
  initPanels();
  String ipAddress = "No WiFi";
  if (WiFi.status() == WL_CONNECTED)
  {
    ipAddress = WiFi.localIP().toString();
  }  else if (WiFi.getMode() & WIFI_AP)
  {
    ipAddress = WiFi.softAPIP().toString();
  }
  panelTitle->setIPAddress(ipAddress);
  initTouchPolling();
  Serial.println("Touch polling active over software SPI; tap the display to log coordinates.");
  initAudio();
  InitRTC::initRTC(timeZone, NTP_SERVER_POOL);
  EspSys::printSystemInfo();

  waitDateTime.begin(1000);
  log_i("==> done");
}

void loop()
{
  int x, y;

  if (!panelDateTime->isHidden() && waitDateTime.isOver())
  {
    panelDateTime->updateDateTime();
  }

  if (getMappedTouch(lcd, x, y))
  {
    // Serial.printf("Key pressed at %3d, %3d\n", x, y);
    if (!panelRadio->isHidden())
      panelRadio->handleKeys(x, y);
    vTaskDelay(pdMS_TO_TICKS(200));
  }

  if (streamStarted)
  {
    uint32_t copyStartedAt = millis();
    copier.copy();
    uint32_t copyDuration = millis() - copyStartedAt;
    if (copyDuration > 1000)
    {
      Serial.printf(
          "Audio copy delayed %lu ms at station %d (%s)\n",
          static_cast<unsigned long>(copyDuration),
          currentStation,
          radioStation[currentStation].name);
    }

    size_t bytesRead = url.totalRead();
    if (bytesRead != lastStreamBytesRead)
    {
      lastStreamBytesRead = bytesRead;
      lastStreamDataAt = millis();
    }
    else if (millis() - lastStreamDataAt >= STREAM_STALL_TIMEOUT_MS)
    {
      Serial.printf(
          "No stream data for %lu ms at station %d (%s); reconnecting\n",
          static_cast<unsigned long>(millis() - lastStreamDataAt),
          currentStation,
          radioStation[currentStation].name);
      stopPlaying();
      startPlaying(currentStation, currentVolume);
    }
  }
  else
  {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}