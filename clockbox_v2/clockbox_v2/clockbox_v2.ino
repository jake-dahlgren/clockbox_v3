#include <WiFi.h>
#include <time.h>
#include <Adafruit_Protomatter.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <Wire.h>
#include <RTCx.h>
#include <Fonts/FreeSansBold12pt7b.h>
#include <Fonts/FreeSansBold18pt7b.h>
#include <Fonts/FreeSans18pt7b.h>
//#include <Fonts/FreeSans9pt7b.h>
#include "FreeSans9pt7b_mod.h"  // customized local font
#include <WiFiClient.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Update.h>

// feature availability
#define USE_WIFI
#define WEB_OTA
#define USE_RTC

// Only enable one of the following three
#define DISP32X64
//#define DISP32X64_MINI

// Some control of display
#define STATUS_LEDS

// user button pins
#define BUTTON_TWO 34
#define BUTTON_THREE 35
#define BUTTON_FOUR 36
// ** HARDWARE SETUP **

// Matrix connections - must match schematic
#define CLK 16
#define OE 15
#define LATCH 4
#define A 23
#define B 19
#define C 5
#define D 17
//#define E   32  // E is not used
#define R1 25
#define G1 27
#define B1 26
#define R2 14
#define G2 13
#define B2 12

// piezo speaker
#define PIEZO 33

// I2C pins
//#define SCL 21 // orig
#define SCL 22
//#define SDA 18 // orig
#define SDA 21

// user LED
#define LED_USER 18

// More matrix setup
// protomatter wants pins in arrays
uint8_t addrPins[] = { A, B, C, D };

// handle differences between some panels
#if defined DISP32X64
uint8_t rgbPins[] = { R1, G1, B1, R2, G2, B2 };
#elif defined DISP32X64_MINI
uint8_t rgbPins[] = { R1, B1, G1, R2, B2, G2 };  // swapped on P2.5 display   
#endif

// set location and API key for weather - go to https://home.openweathermap.org/users/sign_up to get API key
String Location = "Milwaukee,WI,US";
String API_Key = "bf0dd14f9605c8340b58aed09c850d6c";

#define HOST "clockbox" 
// AP connection
const char* ssid = "beans";
const char* password = "dizzyunicorn175";
const char* host = HOST;

// Time server info
const char* ntpServer = "pool.ntp.org";
const long gmtOffset_sec = (-6 * 3600);
const int daylightOffset_sec = 3600;

// stuff for OTA programming
#ifdef WEB_OTA

WebServer server(80);
const String UPDATE_USERNAME="admin";
const String UPDATE_PASSWORD="update";

/* Style */
String style =
"<style>#file-input,input{width:100%;height:44px;border-radius:4px;margin:10px auto;font-size:15px}"
"input{background:#f1f1f1;border:0;padding:0 15px}body{background:#3498db;font-family:sans-serif;font-size:14px;color:#777}"
"#file-input{padding:0;border:1px solid #ddd;line-height:44px;text-align:left;display:block;cursor:pointer}"
"#bar,#prgbar{background-color:#f1f1f1;border-radius:10px}#bar{background-color:#3498db;width:0%;height:10px}"
"form{background:#fff;max-width:258px;margin:75px auto;padding:30px;border-radius:5px;text-align:center}"
".btn{background:#3498db;color:#fff;cursor:pointer}</style>";

/* Login page */
String loginIndex = 
"<form name=loginForm>"
"<h1>"
HOST
" Login</h1>"
"<input name=userid placeholder='User ID'> "
"<input name=pwd placeholder=Password type=Password> "
"<input type=submit onclick=check(this.form) class=btn value=Login></form>"
"<script>"
"function check(form) {"
"if(form.userid.value=='"+UPDATE_USERNAME+"' && form.pwd.value=='"+UPDATE_PASSWORD+"')"
"{window.open('/serverIndex')}"
"else"
"{alert('Error Password or Username')}"
"}"
"</script>" + style;
 
/* Server Index Page */
String serverIndex = 
"<script src='https://ajax.googleapis.com/ajax/libs/jquery/3.2.1/jquery.min.js'></script>"
"<form method='POST' action='#' enctype='multipart/form-data' id='upload_form'>"
"<input type='file' name='update' id='file' onchange='sub(this)' style=display:none>"
"<label id='file-input' for='file'>   Choose file...</label>"
"<input type='submit' class=btn value='Update'>"
"<br><br>"
"<div id='prg'></div>"
"<br><div id='prgbar'><div id='bar'></div></div><br></form>"
"<script>"
"function sub(obj){"
"var fileName = obj.value.split('\\\\');"
"document.getElementById('file-input').innerHTML = '   '+ fileName[fileName.length-1];"
"};"
"$('form').submit(function(e){"
"e.preventDefault();"
"var form = $('#upload_form')[0];"
"var data = new FormData(form);"
"$.ajax({"
"url: '/update',"
"type: 'POST',"
"data: data,"
"contentType: false,"
"processData:false,"
"xhr: function() {"
"var xhr = new window.XMLHttpRequest();"
"xhr.upload.addEventListener('progress', function(evt) {"
"if (evt.lengthComputable) {"
"var per = evt.loaded / evt.total;"
"$('#prg').html('progress: ' + Math.round(per*100) + '%');"
"$('#bar').css('width',Math.round(per*100) + '%');"
"}"
"}, false);"
"return xhr;"
"},"
"success:function(d, s) {"
"console.log('success!') "
"},"
"error: function (a, b, c) {"
"}"
"});"
"});"
"</script>" + style;

String colorPicker = 
"<!DOCTYPE html><html>"
"<head><meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">"
"<link rel=\"icon\" href=\"data:,\">"
"<link rel=\"stylesheet\" href=\"https://stackpath.bootstrapcdn.com/bootstrap/4.3.1/css/bootstrap.min.css\">"
"<script src=\"https://cdnjs.cloudflare.com/ajax/libs/jscolor/2.0.4/jscolor.min.js\"></script>"
"</head><body><div class=\"container\"><div class=\"row\"><h1>Clock Display Color Picker</h1></div>"
"<a class=\"btn btn-primary btn-lg\" href=\"#\" id=\"change_color\" role=\"button\">Change Color</a> "
"<input class=\"jscolor {onFineChange:'update(this)'}\" id=\"rgb\"></div>"
"<script>function update(picker) {document.getElementById('rgb').innerHTML = Math.round(picker.rgb[0]) + ', ' +  Math.round(picker.rgb[1]) + ', ' + Math.round(picker.rgb[2]);"
"document.getElementById(\"change_color\").href=\"colorPicker?red=\" + Math.round(picker.rgb[0]) + \"&green=\" +  Math.round(picker.rgb[1]) + \"&blue=\" + Math.round(picker.rgb[2]) + \"&\";}</script></body></html>";



#endif

// Panel object
Adafruit_Protomatter matrix(
  64,                         // Matrix width in pixels
  5,                          // Bit depth -- 6 here provides maximum color options
                              // 5 and lower tend to flicker less
  1, rgbPins,                 // # of matrix chains, array of 6 RGB pins for each
  4, addrPins,                // # of address pins (height is inferred), array of pins
  CLK, LATCH, OE,  // Other matrix control pins
  true);                      // HERE IS THE MAGIC FOR DOUBLE-BUFFERING!

// scroll tracker

static int scroll_pos = 62;  // in pixels

// flags to be able to show status on display
static int wifi_con = 0;
static int ntp_update = 0;
static int rtc_update = 0;
static int weather_update = 0;
static int rtc_present = 0;
static bool is_OTA_setup;

// for periodic events
static int lastTenSeconds = 0;
static int lastMinute = 0;
static int lastTenMinutes = 0;
static int lastHour = 0;
static int lastDay = 0;

// debug mode flags
static bool wifi_debug_mode;

// red, green, blue, other colors
#define RED (((0xFF & 0xF8) << 8) | ((0x00 & 0xFC) << 3) | (0x00 >> 3))
#define GREEN (((0x00 & 0xF8) << 8) | ((0xFF & 0xFC) << 3) | (0x00 >> 3))
#define BLUE (((0x00 & 0xF8) << 8) | ((0x00 & 0xFC) << 3) | (0xFF >> 3))

#define TIME_COLOR (((0x00 & 0xF8) << 8) | ((0xFF & 0xFC) << 3) | (0x00 >> 3))
#define TIME_COLOR_MED (((0x00 & 0xF8) << 8) | ((0x8F & 0xFC) << 3) | (0x00 >> 3))
#define TIME_COLOR_LOW (((0x00 & 0xF8) << 8) | ((0x5F & 0xFC) << 3) | (0x00 >> 3))
#define TIME_COLOR_DIM (((0x00 & 0xF8) << 8) | ((0x0F & 0xFC) << 3) | (0x00 >> 3))

#define TEMP_COLOR (((0x00 & 0xF8) << 8) | ((0x00 & 0xFC) << 3) | (0xFF >> 3))

#define WEATHER_COLOR (((0x00 & 0xF8) << 8) | ((0x00 & 0xFC) << 3) | (0xFF >> 3))
#define WEATHER_COLOR_MED (((0x00 & 0xF8) << 8) | ((0x00 & 0xFC) << 3) | (0x8F >> 3))
#define WEATHER_COLOR_LOW (((0x00 & 0xF8) << 8) | ((0x00 & 0xFC) << 3) | (0x5F >> 3))
#define WEATHER_COLOR_DIM (((0x00 & 0xF8) << 8) | ((0x00 & 0xFC) << 3) | (0x0F >> 3))

#define STATUS_COLOR_G (((0x00 & 0xF8) << 8) | ((0x0F & 0xFC) << 3) | (0x00 >> 3))
#define STATUS_COLOR_R (((0x0F & 0xF8) << 8) | ((0x00 & 0xFC) << 3) | (0x00 >> 3))

// dynamic color variables
// purple: 0x100119
static uint16_t dynamic_color_565 = (((0x10 & 0xF8) << 8) | ((0x01 & 0xFC) << 3) | (0x19 >> 3));
// toggle display of scrolling weather data
static bool hide_weather = true;

// Setup pins etc.
void setup() {
  is_OTA_setup = false;
  wifi_debug_mode = false;
  // for debugging
  Serial.begin(115200);
  WiFi.disconnect();

  // init user buttons
  pinMode(BUTTON_TWO, INPUT);
  pinMode(BUTTON_THREE, INPUT);
  pinMode(BUTTON_FOUR, INPUT); //hold for wifi debug mode

  // Fix for switch on GPIO2 - enable internal pull-up
  pinMode(2, INPUT_PULLUP);

  // set output for piezo - others handled by matrix lib
  pinMode(PIEZO,OUTPUT);
  digitalWrite(PIEZO,HIGH);

  // set user LED to out
  pinMode(LED_USER, OUTPUT);
  digitalWrite(LED_USER, LOW);
  delay(100); //for setup to finish
#ifdef USE_WIFI

/*
0  ARDUINO_EVENT_WIFI_READY               < ESP32 WiFi ready
1  ARDUINO_EVENT_WIFI_SCAN_DONE                < ESP32 finish scanning AP
2  ARDUINO_EVENT_WIFI_STA_START                < ESP32 station start
3  ARDUINO_EVENT_WIFI_STA_STOP                 < ESP32 station stop
4  ARDUINO_EVENT_WIFI_STA_CONNECTED            < ESP32 station connected to AP
5  ARDUINO_EVENT_WIFI_STA_DISCONNECTED         < ESP32 station disconnected from AP
6  ARDUINO_EVENT_WIFI_STA_AUTHMODE_CHANGE      < the auth mode of AP connected by ESP32 station changed
7  ARDUINO_EVENT_WIFI_STA_GOT_IP               < ESP32 station got IP from connected AP
8  ARDUINO_EVENT_WIFI_STA_LOST_IP              < ESP32 station lost IP and the IP is reset to 0
9  ARDUINO_EVENT_WPS_ER_SUCCESS       < ESP32 station wps succeeds in enrollee mode
10 ARDUINO_EVENT_WPS_ER_FAILED        < ESP32 station wps fails in enrollee mode
11 ARDUINO_EVENT_WPS_ER_TIMEOUT       < ESP32 station wps timeout in enrollee mode
12 ARDUINO_EVENT_WPS_ER_PIN           < ESP32 station wps pin code in enrollee mode
13 ARDUINO_EVENT_WIFI_AP_START                 < ESP32 soft-AP start
14 ARDUINO_EVENT_WIFI_AP_STOP                  < ESP32 soft-AP stop
15 ARDUINO_EVENT_WIFI_AP_STACONNECTED          < a station connected to ESP32 soft-AP
16 ARDUINO_EVENT_WIFI_AP_STADISCONNECTED       < a station disconnected from ESP32 soft-AP
17 ARDUINO_EVENT_WIFI_AP_STAIPASSIGNED         < ESP32 soft-AP assign an IP to a connected station
18 ARDUINO_EVENT_WIFI_AP_PROBEREQRECVED        < Receive probe request packet in soft-AP interface
19 ARDUINO_EVENT_WIFI_AP_GOT_IP6               < ESP32 ap interface v6IP addr is preferred
19 ARDUINO_EVENT_WIFI_STA_GOT_IP6              < ESP32 station interface v6IP addr is preferred
20 ARDUINO_EVENT_ETH_START                < ESP32 ethernet start
21 ARDUINO_EVENT_ETH_STOP                 < ESP32 ethernet stop
22 ARDUINO_EVENT_ETH_CONNECTED            < ESP32 ethernet phy link up
23 ARDUINO_EVENT_ETH_DISCONNECTED         < ESP32 ethernet phy link down
24 ARDUINO_EVENT_ETH_GOT_IP               < ESP32 ethernet got IP from connected AP
19 ARDUINO_EVENT_ETH_GOT_IP6              < ESP32 ethernet interface v6IP addr is preferred
25 ARDUINO_EVENT_MAX
*/

  //connect to WiFi - we will defer connection verification to loop
  Serial.printf("Connecting to %s ", ssid);

  //WiFi.mode(WIFI_AUTH_WPA2_ENTERPRISE);
  
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid, password);
#endif
  // a little delay to allow WiFi to connect - likely a better way...
  delay(2000);

  if(digitalRead(BUTTON_FOUR) == LOW) {
    wifi_debug_mode = true;
    Serial.println("Starting in WiFi debug mode - System will wait for connection");
  }
  

  // fire up display
  ProtomatterStatus status = matrix.begin();
  Serial.print("Protomatter begin() status: ");
  Serial.println((int)status);
  if (status != PROTOMATTER_OK) {
    // DO NOT CONTINUE if matrix setup encountered an error.
    for (;;)
      ;
  }

  matrix.setTextWrap(false);  // Allow text to run off right edge
  matrix.setTextSize(1);
  matrix.setCursor(1, 1);
  matrix.setTextColor(TIME_COLOR);
  if (wifi_debug_mode) {
    matrix.print("Start Debug");
    matrix.setCursor(1, 12);
    matrix.print("wait-WIFI");
  } else {
    matrix.print("Start");
  }
  matrix.show();

#ifdef USE_RTC
  // init i2C
  Wire.begin(SDA, SCL);
  Serial.println();
  Serial.println("Autoprobing for a RTC...");
  if (rtc.autoprobe()) {
    // Found something, hopefully a clock.
    Serial.print("Autoprobe found ");
    Serial.print(rtc.getDeviceName());
    Serial.print(" at 0x");
    Serial.println(rtc.getAddress(), HEX);
    rtc_present = 1;

    // just in case first time
    rtc.enableBatteryBackup();
    rtc.startClock();
  } else {
    // Nothing found at any of the addresses listed.
    Serial.println("No RTCx found");
  }
#endif



  // check for connection and set flag
  wifi_con = WiFi.isConnected();

  if (wifi_debug_mode) {
    Serial.print("waiting for connection.");
  }
  int print_interval = 0;
  while (wifi_debug_mode && !wifi_con) {
    print_interval++;
    delay(500);
    wifi_con = WiFi.isConnected();
    Serial.print(".");
    if (print_interval > 20) {
      Serial.printf("\n Wifi Debug: %s  Is connected: %s | still waiting.", wifi_debug_mode?"true":"false", wifi_con?"true":"false");
      print_interval = 0;
    }
  }
  if (wifi_debug_mode) {
    Serial.println("\n Got WiFi Connection!");
  }


  //init and get the time
  if (wifi_con) {
    configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);
  }

#ifdef WEB_OTA
  setupOTA();
#endif
  if (wifi_debug_mode) {
    tone(PIEZO,1000,150);
    delay(250);
    tone(PIEZO,1000,150);
    delay(250);
    tone(PIEZO,1000,150);
  } else {
    tone(PIEZO,1000,100);
    delay(400);
    //tone(PIEZO,1000,200);
  }

}

unsigned long previousMillis = 0;
unsigned long reconnect_interval = 30000;

void loop() {
  // Strings
  static char weather[150] = "Weather Report - look out window.";
  static bool has_weather_data = false;
  static char timetime[150];
  static uint8_t brightness = 5;
  //static bool hide_weather = true;
  static bool hide_status_leds = true;
  static int16_t debounce_timer_4 = 5;
  static int16_t debounce_timer_3 = 5;
  static int16_t debounce_timer_2 = 5;

#ifdef WEB_OTA
  server.handleClient();
#endif

  // this essentially sets the speed of the scrolling message
  // use larger delay for slower scoll (default 30 ticks)
  delay(30);
  // button debouncing ---------------------
  if ((debounce_timer_4 > 0) && (digitalRead(BUTTON_FOUR) == 1)) {
    debounce_timer_4--;
  }
  if ((debounce_timer_3 > 0) && (digitalRead(BUTTON_THREE) == 1)) {
    debounce_timer_3--;
  }
  if ((debounce_timer_2 > 0) && (digitalRead(BUTTON_TWO) == 1)) {
    debounce_timer_2--;
  }

  //reading buttons ---------------------------------
  if (digitalRead(BUTTON_FOUR) == 0 && (debounce_timer_4 == 0)) {
    brightness--;
    if (brightness == 0) {
      brightness = 5;
    }
    debounce_timer_4 = 5;
  }
  if (digitalRead(BUTTON_THREE) == 0 && (debounce_timer_3 == 0)) {
    hide_status_leds = !hide_status_leds;
    debounce_timer_3 = 5;
  }
  if (digitalRead(BUTTON_TWO) == 0 && (debounce_timer_2 == 0)) {
    hide_weather = !hide_weather;
    debounce_timer_2 = 5;
  }

  // toggle USER LED --------------------------------
  digitalWrite(LED_USER, !digitalRead(LED_USER));

  // check again for connection and set flag
  wifi_con = WiFi.isConnected();

  // try to reconnected if disconnected
  if (!wifi_con)
  {
    unsigned long currentMillis = millis();
    // if WiFi is down, try reconnecting
    if ((WiFi.status() != WL_CONNECTED) && (currentMillis - previousMillis >=reconnect_interval)) {
      Serial.print(millis());
      Serial.println("Reconnecting to WiFi...");
      WiFi.disconnect();
      WiFi.reconnect();
      previousMillis = currentMillis;
    }
  }

  struct tm timeinfo;

  if (wifi_con) {
    // get current time
    if (!getLocalTime(&timeinfo)) {
      Serial.println("Failed to obtain time from ntp");

      // attempt to reconfigure ntp
      configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);
    } else {
      // We get here if successfull got time.  Update RTC if present.
      if (rtc_present) {
        rtc.setClock((RTCx::tm*)&timeinfo);
        rtc_update = 1;
      }
    }
  }
  else if (rtc_present)  // get it from RTC
  {
    rtc.readClock((RTCx::tm*)&timeinfo);
  }

  // TASKS
  // run every 10 seconds
  if (timeinfo.tm_sec / 10 != lastTenSeconds) {
    lastTenSeconds = timeinfo.tm_sec / 10;
    // add tasks here
    if (wifi_con && !has_weather_data) {
      weather_update = getWeather(weather);
      has_weather_data = true;
    }

  }

  // minutely tasks
  if (timeinfo.tm_min != lastMinute) {
    lastMinute = timeinfo.tm_min;
    // add tasks here
    //try to setup OTA if it failed before
    setupOTA();
  }

  // ten minutely tasks
  if (timeinfo.tm_min / 10 != lastTenMinutes) {
    lastTenMinutes = timeinfo.tm_min / 10;
    // get weather
    if (wifi_con) {
      weather_update = getWeather(weather);
    }

  }

  // hourly tasks
  if (timeinfo.tm_hour != lastHour) {
    lastHour = timeinfo.tm_hour;
    // add tasks here
  }

  // daily tasks
  if (timeinfo.tm_wday != lastDay) {
    lastDay = timeinfo.tm_wday;

    // update time from ntp
    if (wifi_con) {
      configTime(gmtOffset_sec, daylightOffset_sec, ntpServer);
      ntp_update = 1;
    }
  }

  // Clear background
  matrix.fillScreen(0);

  FormatTimeString(timetime, timeinfo);

  matrix.setFont(&FreeSansBold12pt7b);

  // center time - do not use strlen, rather, check if leading char is space
  if (timetime[0] == ' ')
    matrix.setCursor(1, 16); // 16
  else
    matrix.setCursor(1, 16); // 16

  if (hide_weather) {
    matrix.setCursor(1, 24);
  }

  switch(brightness) {
    case 1:
      matrix.setTextColor(TIME_COLOR_DIM);
      break;
    case 2:
      matrix.setTextColor(TIME_COLOR_LOW);
      break;
    case 3:
      matrix.setTextColor(TIME_COLOR_MED);
      break;
    case 4:
      matrix.setTextColor(TIME_COLOR);
      break;
    case 5: 
      matrix.setTextColor(dynamic_color_565);
      break;
    default:
    matrix.setTextColor(TIME_COLOR);
  }
  //matrix.setTextColor(TIME_COLOR);
  matrix.print(timetime);

  matrix.setTextSize(1);
  matrix.setFont(&FreeSans9pt7b);

  matrix.setCursor(scroll_pos, 29);
  scroll_pos--;
  if ((scroll_pos + (((int)strlen(weather)) * 10)) < 30) {
    scroll_pos = 60;
  }
  switch(brightness) {
    case 1:
      matrix.setTextColor(WEATHER_COLOR_DIM);
      break;
    case 2:
      matrix.setTextColor(WEATHER_COLOR_LOW);
      break;
    case 3:
      matrix.setTextColor(WEATHER_COLOR_MED);
      break;
    case 4:
      matrix.setTextColor(WEATHER_COLOR);
      break;
    case 5:
      matrix.setTextColor(dynamic_color_565);
      break;
    default:
    matrix.setTextColor(WEATHER_COLOR);
  }
  if (!hide_weather) {
    matrix.print(weather);
  }
  //matrix.setTextColor(WEATHER_COLOR);
  //matrix.print(weather);

#ifdef STATUS_LEDS
  // set status leds wifi
  if (!hide_status_leds) {
    if (wifi_con)
      matrix.drawPixel(0, 0, STATUS_COLOR_G);
    else
      matrix.drawPixel(0, 0, STATUS_COLOR_R);

    // set status weather
    if (weather_update)
      matrix.drawPixel(0, 1, STATUS_COLOR_G);
    else
      matrix.drawPixel(0, 1, STATUS_COLOR_R);

    // set status ntp
    if (ntp_update)
      matrix.drawPixel(0, 2, STATUS_COLOR_G);
    else
      matrix.drawPixel(0, 2, STATUS_COLOR_R);

    // set status rtc
    if (rtc_update)
      matrix.drawPixel(0, 3, STATUS_COLOR_G);
    else
      matrix.drawPixel(0, 3, STATUS_COLOR_R);

    // set status OTA
    if (is_OTA_setup) {
      matrix.drawPixel(0, 4, STATUS_COLOR_G);
    } else {
      matrix.drawPixel(0, 4, STATUS_COLOR_R);
    }
  }

#endif

  matrix.show();

}


int getWeather(char* weather) {
  static const String wind_dir_arr[] = {"N","NNE","NE","ENE",
                                        "E","ESE", "SE", "SSE",
                                        "S","SSW","SW","WSW",
                                        "W","WNW","NW","NNW"};
  HTTPClient http;
  String payload;
  char conditions[50];
  // specify request destination
  Serial.print("[HTTP] begin...\n");
  if (http.begin("http://api.openweathermap.org/data/2.5/weather?q=" + Location + "&APPID=" + API_Key + "&units=imperial"))  // HTTP
  {
    Serial.print("[HTTP] GET...\n");
    // start connection and send HTTP header
    int httpCode = http.GET();

    // httpCode will be negative on error
    if (httpCode > 0)  // check the returning code
    {
      // HTTP header has been send and Server response header has been handled
      Serial.printf("[HTTP] GET... code: %d\n", httpCode);

      // file found at server
      if (httpCode == HTTP_CODE_OK || httpCode == HTTP_CODE_MOVED_PERMANENTLY) {
        payload = http.getString();
        Serial.println(payload);
      }
    } else {
      Serial.printf("[HTTP] GET... failed, error: %s\n",
                    http.errorToString(httpCode).c_str());
      return 0;  // error
    }

    /*
         {"coord":{"lon":77.75,"lat":20.9333},
         "weather":[{"id":804,"main":"Clouds","description":"overcast clouds","icon":"04n"}],
         "base":"stations","main":{"temp":301.45,"feels_like":303.3,"temp_min":301.45,
         "temp_max":301.45,"pressure":1004,"humidity":62,"sea_level":1004,"grnd_level":966},
         "visibility":10000,"wind":{"speed":3.14,"deg":293,"gust":7.39},"clouds":{"all":94},
         "dt":1628958953,"sys":{"country":"IN","sunrise":1628900858,"sunset":1628947200},
         "timezone":19800,"id":1278718,"name":"Amrāvati","cod":200}
      */

    StaticJsonDocument<1024> doc;

    DeserializationError error = deserializeJson(doc, payload);

    if (error) {
      Serial.print(F("deserializeJson() failed: "));
      Serial.println(error.f_str());
      return 0;
    }

    //      float coord_lon = doc["coord"]["lon"]; // 77.75
    //      float coord_lat = doc["coord"]["lat"]; // 20.9333
    JsonObject weather_0 = doc["weather"][0];
    //      int weather_0_id = weather_0["id"]; // 804
    //      const char* weather_0_main = weather_0["main"]; // "Clouds"
    //      const char* weather_0["description"];  // "overcast clouds"
    strcpy(conditions, weather_0["description"]); 
                                                   //strcat(conditions,"        ");
    //      const char* weather_0_icon = weather_0["icon"]; // "04n"
    //
    //      const char* base = doc["base"]; // "stations"
    //
    JsonObject main = doc["main"];
    float main_temp = main["temp"];  // 301.45
    float main_feels_like = main["feels_like"]; // 303.3
    //      float main_temp_min = main["temp_min"]; // 301.45
    //      float main_temp_max = main["temp_max"]; // 301.45
    float main_pressure = main["pressure"];  // 1004
    int main_humidity = main["humidity"];    // 62
    //      int main_sea_level = main["sea_level"]; // 1004
    //      int main_grnd_level = main["grnd_level"]; // 966
    //
    //      int visibility = doc["visibility"]; // 10000
    //
    JsonObject wind = doc["wind"];
    float wind_speed = wind["speed"];  // 3.14
    int wind_deg = wind["deg"];        // 293
    //      float wind_gust = wind["gust"]; // 7.39
    //      int clouds_all = doc["clouds"]["all"]; // 94
    //      long dt = doc["dt"]; // 1628958953
    //      JsonObject sys = doc["sys"];
    //      const char* sys_country = sys["country"]; // "IN"
    //      long sys_sunrise = sys["sunrise"]; // 1628900858
    //      long sys_sunset = sys["sunset"]; // 1628947200
    //
    //      int timezone = doc["timezone"]; // 19800
    //      long id = doc["id"]; // 1278718
    //      const char* name = doc["name"]; // "Amrāvati"
    //      int cod = doc["cod"]; // 200

    int wind_dir_index = ((int) floor((wind_deg/22.5) + 0.5)) % 16;
    
    // print data
    Serial.printf("Temperature = %.2f°F\r\n", main_temp);
    Serial.printf("Feels Like = %.2f°F\r\n", main_feels_like);
    Serial.printf("Humidity = %d %%\r\n", main_humidity);
    Serial.printf("Pressure = %.3f bar\r\n", main_pressure); 
    Serial.printf("Wind speed = %.1f mph\r\n", wind_speed);
    Serial.printf("Wind degree = %d°\r\n\r\n", wind_deg);

    // custom font ~ == degree symbol
    sprintf(weather, "%.0f~F %s, FL:%.0f~F,   Wind:%.0fmph %s",
            main_temp, conditions, main_feels_like, wind_speed, wind_dir_arr[wind_dir_index]); 

  } else {
    Serial.println("[HTTP] .begin() failed");
  }

  http.end();  //Close connection
  return 1;    // worked
}

int FormatTimeString(char* timestring, struct tm& timeinfo) {
  //Serial.println(&timeinfo, "%A, %B %d %Y %I:%M:%S %p");

  strftime(timestring, 100, "%I:%M", &timeinfo);

  // see if leading digit is 0 and replace from space if so
  if (timestring[0] == '0') {
    timestring[0] = ' ';
  }
  //Serial.println(timestring);

  return 1;
}

#ifdef WEB_OTA

/* setup OTA function */
void setupOTA(void) {

  int connect_attempts = 10;

  if (is_OTA_setup) {
    Serial.printf("\ncalled setupOTA, but already running!\n");
    return; //OTA is already set up
  }

  // Wait for connection
  while ((WiFi.status() != WL_CONNECTED) && (connect_attempts > 0)) {
    delay(500);
    Serial.print(".");
    connect_attempts--;
  }

  if(!connect_attempts)
  { //timed out
    Serial.print("....no WiFi\n");
    return;
  }

  Serial.println("");
  Serial.print("Connected to ");
  Serial.println(ssid);
  Serial.print("IP address: ");
  Serial.println(WiFi.localIP());

  /*use mdns for host name resolution*/
  if (!MDNS.begin(host)) { //http://esp32.local
    Serial.println("Error setting up MDNS responder!");
    while (1) {
      delay(1000);
    }
  }
  Serial.println("mDNS responder started");
  /*return index page which is stored in serverIndex */
  // add color picker ----------------------------------
  server.on("/colorPicker", HTTP_GET, []() {
    uint8_t red_factor = 0;
    uint8_t green_factor = 0;
    uint8_t blue_factor = 0;
    bool color_update = false;
    if (server.hasArg("red")) {
      red_factor = server.arg("red").toInt();
      color_update = true;
    }
    if (server.hasArg("green")) {
      green_factor = server.arg("green").toInt();
      color_update = true;
    }
    if (server.hasArg("blue")) {
      blue_factor = server.arg("blue").toInt();
      color_update = true;
    }
    if (server.hasArg("toggleweather")) {
      hide_weather = !hide_weather;
    }
    if (color_update) {
      dynamic_color_565 = (((red_factor & 0xF8) << 8) | ((green_factor & 0xFC) << 3) | (blue_factor >> 3));
      server.sendHeader("Connection", "close");
      server.send(200, "text/html", colorPicker);
    } else {
      server.sendHeader("Connection", "close");
      server.send(200, "text/html", colorPicker);
    }
  });
  //----------------------------------------------------
  server.on("/", HTTP_GET, []() {
    server.sendHeader("Connection", "close");
    server.send(200, "text/html", loginIndex);
  });
  server.on("/serverIndex", HTTP_GET, []() {
    server.sendHeader("Connection", "close");
    server.send(200, "text/html", serverIndex);
  });
  /*handling uploading firmware file */
  server.on("/update", HTTP_POST, []() {
    server.sendHeader("Connection", "close");
    server.send(200, "text/plain", (Update.hasError()) ? "FAIL" : "OK");
    ESP.restart();
  }, []() {
    HTTPUpload& upload = server.upload();
    if (upload.status == UPLOAD_FILE_START) {
      Serial.printf("Update: %s\n", upload.filename.c_str());
      if (!Update.begin(UPDATE_SIZE_UNKNOWN)) { //start with max available size
        Update.printError(Serial);
      }
    } else if (upload.status == UPLOAD_FILE_WRITE) {
      /* flashing firmware to ESP*/
      if (Update.write(upload.buf, upload.currentSize) != upload.currentSize) {
        Update.printError(Serial);
      }
    } else if (upload.status == UPLOAD_FILE_END) {
      if (Update.end(true)) { //true to set the size to the current progress
        Serial.printf("Update Success: %u\nRebooting...\n", upload.totalSize);
        // might not be right -----------------
          //delay(10);
          //ESP.restart();
        //-------------------------------------
      } else {
        Update.printError(Serial);
      }
    }
  });
  server.begin();
  is_OTA_setup = true;
}

#endif