// rweather - a Deskbar tray weather item for Haiku.
//
// It shows the current weather for one place in the Deskbar tray, next to the
// clock: a small drawn glyph (sun, moon, cloud, rain, snow, thunder, fog) and
// the temperature. Clicking it opens a menu with the details and a three-day
// forecast. Like rtemperature, the executable adds a replicant to the tray and
// quits, so everything lives inside Deskbar and nothing is left in the team
// list; Deskbar persists its shelf, so the item comes back after a reboot.
//
// The data comes from Open-Meteo (https://open-meteo.com), which needs no API
// key. It is fetched over plain HTTP, not HTTPS, and that is deliberate: on an
// x86 hybrid Haiku this add-on has to be a gcc2 binary (see below), and the
// gcc2 build of libbnetapi has no TLS -- BSecureSocket::Connect() returns
// B_NOT_SUPPORTED there. Open-Meteo still answers on port 80. Nothing sent or
// received is private: a latitude, a longitude and a public forecast.
//
// The menu also draws the next 24 hours (temperature and chance of
// precipitation) from the same Open-Meteo answer. Official weather alerts
// come from the Korea Meteorological Administration, for places in South
// Korea only: see "official weather alerts" below.
//
// The last good forecast is kept in ~/config/settings/RWeather_cache. When
// the item starts it shows that at once and then refreshes; when a refresh
// fails it keeps showing it, marked with its age ("Updated 3 h ago, offline").
//
// On battery power the refresh interval is four times as long (an hour rather
// than 15 minutes). The battery is read the way R Battery reads it, from the
// ACPI battery driver at /dev/power/acpi_battery/N; no battery, or one that is
// not discharging, counts as AC power.
//
// Every network request runs on its own thread and reports back with a
// BMessage. Deskbar's window thread is never blocked on the network; a stalled
// request would otherwise freeze the whole Deskbar.
//
// IMPORTANT - build with the PRIMARY architecture. On an x86 hybrid Haiku,
// Deskbar is the x86_gcc2 binary and can only load add-ons of the same
// architecture, so this must be built with the gcc2 compiler (the default
// `g++`). The code is kept gcc2-compatible for that reason: no C++11, no STL.
//
// Build:  make
// Use:    ./rweather            add it to the tray
//         ./rweather --remove   take it back out
//         ./rweather --print    fetch once, print the weather and exit

#include <Application.h>
#include <Button.h>
#include <Deskbar.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <NetworkAddress.h>
#include <Notification.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <Roster.h>
#include <ScrollView.h>
#include <Socket.h>
#include <String.h>
#include <StringView.h>
#include <TextControl.h>
#include <View.h>
#include <Window.h>

#include <Drivers.h>
#include <fcntl.h>
#include <image.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define APP_SIGNATURE	"application/x-vnd.rainygirl-RWeather"
#define REPLICANT_NAME	"rweather"
#define DEGREE			"\xc2\xb0"

// Every weather glyph is one solid color, like the other tray icons.
static const rgb_color kGlyphColor = { 0, 0, 0, 255 };
// The one colored mark: a weather alert in force.
static const rgb_color kAlertColor = { 220, 40, 30, 255 };

static const uint32 kMsgTick = 'tick';
static const uint32 kMsgWeather = 'wthr';
static const uint32 kMsgRefresh = 'rfsh';
static const uint32 kMsgLocation = 'loca';
static const uint32 kMsgSetLocation = 'sloc';
static const uint32 kMsgCelsius = 'cels';
static const uint32 kMsgFahrenheit = 'fahr';
static const uint32 kMsgRemove = 'rmov';
static const uint32 kMsgSearch = 'srch';
static const uint32 kMsgSearchDone = 'srdn';
static const uint32 kMsgPick = 'pick';

// The tick only decides whether a fetch is due; the intervals are below.
// On battery power both are multiplied by kBatteryFactor.
static const bigtime_t kTickInterval = 60000000LL;
static const bigtime_t kRefreshInterval = 15 * 60000000LL;
static const bigtime_t kRetryInterval = 2 * 60000000LL;
static const int kBatteryFactor = 4;
static const bigtime_t kNetworkTimeout = 10000000LL;

static const int kForecastDays = 4;
static const int kForecastHours = 24;
static const int kMaxResults = 10;
static const int kMaxAlerts = 8;


// ---- settings ---------------------------------------------------------------

struct Settings {
	double	latitude;
	double	longitude;
	bool	fahrenheit;
	char	name[128];
};


static void
DefaultSettings(Settings* settings)
{
	settings->latitude = 37.566;
	settings->longitude = 126.9784;
	settings->fahrenheit = false;
	strcpy(settings->name, "Seoul");
}


static bool
SettingsPath(BPath* path)
{
	if (find_directory(B_USER_SETTINGS_DIRECTORY, path) != B_OK)
		return false;
	return path->Append("RWeather") == B_OK;
}


// A plain key=value text file, so it can be read and edited by hand.
static void
LoadSettings(Settings* settings)
{
	DefaultSettings(settings);

	BPath path;
	if (!SettingsPath(&path))
		return;
	FILE* file = fopen(path.Path(), "r");
	if (file == NULL)
		return;

	char line[256];
	while (fgets(line, sizeof(line), file) != NULL) {
		line[strcspn(line, "\r\n")] = '\0';
		if (strncmp(line, "lat=", 4) == 0)
			settings->latitude = atof(line + 4);
		else if (strncmp(line, "lon=", 4) == 0)
			settings->longitude = atof(line + 4);
		else if (strncmp(line, "unit=", 5) == 0)
			settings->fahrenheit = line[5] == 'F';
		else if (strncmp(line, "name=", 5) == 0 && line[5] != '\0') {
			strncpy(settings->name, line + 5, sizeof(settings->name) - 1);
			settings->name[sizeof(settings->name) - 1] = '\0';
		}
	}
	fclose(file);
}


static void
SaveSettings(const Settings& settings)
{
	BPath path;
	if (!SettingsPath(&path))
		return;
	FILE* file = fopen(path.Path(), "w");
	if (file == NULL)
		return;
	fprintf(file, "lat=%.4f\nlon=%.4f\nunit=%c\nname=%s\n", settings.latitude,
		settings.longitude, settings.fahrenheit ? 'F' : 'C', settings.name);
	fclose(file);
}


// ---- HTTP -------------------------------------------------------------------

// One blocking HTTP/1.0 GET. HTTP/1.0 keeps the body unchunked, and the
// server closes the connection when it is done, so the body is simply
// everything after the headers.
static bool
HttpGet(const char* host, const char* path, BString* body, BString* error)
{
	BNetworkAddress address;
	if (address.SetTo(host, 80) != B_OK) {
		*error = "Cannot resolve ";
		*error << host;
		return false;
	}

	BSocket socket;
	if (socket.Connect(address, kNetworkTimeout) != B_OK) {
		*error = "Cannot connect to ";
		*error << host;
		return false;
	}
	socket.SetTimeout(kNetworkTimeout);

	BString request;
	request << "GET " << path << " HTTP/1.0\r\n"
		<< "Host: " << host << "\r\n"
		<< "User-Agent: RWeather/1.2 (Haiku)\r\n"
		<< "Accept: */*\r\n"
		<< "Connection: close\r\n\r\n";

	const char* data = request.String();
	int32 left = request.Length();
	while (left > 0) {
		ssize_t written = socket.Write(data, left);
		if (written <= 0) {
			*error = "Request failed";
			return false;
		}
		data += written;
		left -= written;
	}

	BString response;
	char buffer[4096];
	for (;;) {
		ssize_t got = socket.Read(buffer, sizeof(buffer));
		if (got <= 0)
			break;
		response.Append(buffer, got);
		if (response.Length() > 1024 * 1024)
			break;
	}

	int status = 0;
	if (sscanf(response.String(), "HTTP/%*d.%*d %d", &status) != 1) {
		*error = "No response";
		return false;
	}
	int32 headerEnd = response.FindFirst("\r\n\r\n");
	if (headerEnd < 0) {
		*error = "Truncated response";
		return false;
	}
	if (status != 200) {
		error->SetTo("");
		*error << "HTTP status " << (int32)status;
		return false;
	}
	response.CopyInto(*body, headerEnd + 4, response.Length() - headerEnd - 4);
	return true;
}


static void
UrlEncode(const char* text, BString* out)
{
	static const char* kHex = "0123456789ABCDEF";
	for (const unsigned char* p = (const unsigned char*)text; *p != 0; p++) {
		unsigned char c = *p;
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'
			|| c == '~') {
			out->Append((char)c, 1);
		} else {
			char escaped[4];
			escaped[0] = '%';
			escaped[1] = kHex[c >> 4];
			escaped[2] = kHex[c & 0x0f];
			escaped[3] = '\0';
			out->Append(escaped);
		}
	}
}


// ---- a tiny JSON extractor for the few known keys --------------------------

// Given a pointer at '{' or '[', returns the pointer just past its match.
static const char*
SkipContainer(const char* p)
{
	int depth = 0;
	bool inString = false;
	for (; *p != '\0'; p++) {
		if (inString) {
			if (*p == '\\' && p[1] != '\0')
				p++;
			else if (*p == '"')
				inString = false;
			continue;
		}
		if (*p == '"')
			inString = true;
		else if (*p == '{' || *p == '[')
			depth++;
		else if (*p == '}' || *p == ']') {
			if (--depth == 0)
				return p + 1;
		}
	}
	return p;
}


// Copies the object or array stored under "key" into *out. The quotes around
// the key keep "current" from matching "current_units".
static bool
JsonSection(const char* json, const char* key, BString* out)
{
	BString pattern;
	pattern << "\"" << key << "\":";
	const char* p = strstr(json, pattern.String());
	if (p == NULL)
		return false;
	p += pattern.Length();
	while (*p == ' ')
		p++;
	if (*p != '{' && *p != '[')
		return false;
	const char* end = SkipContainer(p);
	out->SetTo(p, end - p);
	return true;
}


static bool
JsonNumber(const char* json, const char* key, double* value)
{
	BString pattern;
	pattern << "\"" << key << "\":";
	const char* p = strstr(json, pattern.String());
	if (p == NULL)
		return false;
	p += pattern.Length();
	while (*p == ' ')
		p++;
	if (*p != '-' && (*p < '0' || *p > '9'))
		return false;
	*value = atof(p);
	return true;
}


static void
AppendUtf8(BString* out, unsigned int code)
{
	char buffer[4];
	int length;
	if (code < 0x80) {
		buffer[0] = (char)code;
		length = 1;
	} else if (code < 0x800) {
		buffer[0] = (char)(0xc0 | (code >> 6));
		buffer[1] = (char)(0x80 | (code & 0x3f));
		length = 2;
	} else {
		buffer[0] = (char)(0xe0 | (code >> 12));
		buffer[1] = (char)(0x80 | ((code >> 6) & 0x3f));
		buffer[2] = (char)(0x80 | (code & 0x3f));
		length = 3;
	}
	out->Append(buffer, length);
}


static bool
JsonString(const char* json, const char* key, BString* out)
{
	BString pattern;
	pattern << "\"" << key << "\":";
	const char* p = strstr(json, pattern.String());
	if (p == NULL)
		return false;
	p += pattern.Length();
	while (*p == ' ')
		p++;
	if (*p != '"')
		return false;
	p++;

	out->SetTo("");
	for (; *p != '\0' && *p != '"'; p++) {
		if (*p != '\\') {
			out->Append(p, 1);
			continue;
		}
		p++;
		switch (*p) {
			case 'n': out->Append("\n"); break;
			case 't': out->Append("\t"); break;
			case 'u':
			{
				char hex[5];
				strncpy(hex, p + 1, 4);
				hex[4] = '\0';
				if (strlen(hex) == 4) {
					AppendUtf8(out, (unsigned int)strtoul(hex, NULL, 16));
					p += 4;
				}
				break;
			}
			case '\0': return true;
			default: out->Append(p, 1); break;
		}
	}
	return true;
}


// Reads up to `max` numbers from the array stored under "key".
static int
JsonNumberArray(const char* json, const char* key, double* values, int max)
{
	BString array;
	if (!JsonSection(json, key, &array))
		return 0;
	const char* p = array.String() + 1;
	int count = 0;
	while (count < max && *p != '\0' && *p != ']') {
		while (*p == ' ' || *p == ',')
			p++;
		if (*p == ']' || *p == '\0')
			break;
		values[count++] = strncmp(p, "null", 4) == 0 ? 0.0 : atof(p);
		while (*p != '\0' && *p != ',' && *p != ']')
			p++;
	}
	return count;
}


// ---- weather ----------------------------------------------------------------

struct Weather {
	double	temperature;
	double	feelsLike;
	double	humidity;
	double	wind;
	int32	code;
	bool	isDay;
	int32	days;
	int32	dayCode[kForecastDays];
	double	dayMax[kForecastDays];
	double	dayMin[kForecastDays];
	char	dayName[kForecastDays][4];
	char	dayDate[kForecastDays][11];		// YYYY-MM-DD, the place's own date
	// The next hours from the current one, in the place's own time.
	int32	hours;
	double	hourTemp[kForecastHours];
	int32	hourPrecip[kForecastHours];		// chance of precipitation, %
	int32	hourOfDay[kForecastHours];
	bool	fahrenheit;
};


static const char*
ConditionName(int code)
{
	switch (code) {
		case 0: return "Clear";
		case 1: return "Mainly clear";
		case 2: return "Partly cloudy";
		case 3: return "Overcast";
		case 45: return "Fog";
		case 48: return "Rime fog";
		case 51: case 53: case 55: return "Drizzle";
		case 56: case 57: return "Freezing drizzle";
		case 61: return "Light rain";
		case 63: return "Rain";
		case 65: return "Heavy rain";
		case 66: case 67: return "Freezing rain";
		case 71: return "Light snow";
		case 73: return "Snow";
		case 75: return "Heavy snow";
		case 77: return "Snow grains";
		case 80: case 81: return "Rain showers";
		case 82: return "Heavy showers";
		case 85: case 86: return "Snow showers";
		case 95: return "Thunderstorm";
		case 96: case 99: return "Thunderstorm, hail";
	}
	return "Unknown";
}


static int
Round(double value)
{
	return (int)floor(value + 0.5);
}


static void
DayName(const char* isoDate, char* out)
{
	struct tm date;
	memset(&date, 0, sizeof(date));
	strcpy(out, "---");
	if (sscanf(isoDate, "%d-%d-%d", &date.tm_year, &date.tm_mon,
			&date.tm_mday) != 3)
		return;
	date.tm_year -= 1900;
	date.tm_mon -= 1;
	date.tm_hour = 12;
	if (mktime(&date) == (time_t)-1)
		return;
	static const char* kDays[] = {
		"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"
	};
	strcpy(out, kDays[date.tm_wday % 7]);
}


static bool
FetchWeather(const Settings& settings, Weather* weather, BString* error)
{
	char path[512];
	snprintf(path, sizeof(path),
		"/v1/forecast?latitude=%.4f&longitude=%.4f"
		"&current=temperature_2m,apparent_temperature,relative_humidity_2m,"
		"is_day,weather_code,wind_speed_10m"
		"&daily=weather_code,temperature_2m_max,temperature_2m_min"
		"&hourly=temperature_2m,precipitation_probability&forecast_hours=%d"
		"&timezone=auto&forecast_days=%d%s",
		settings.latitude, settings.longitude, kForecastHours, kForecastDays,
		settings.fahrenheit
			? "&temperature_unit=fahrenheit&wind_speed_unit=mph" : "");

	BString body;
	if (!HttpGet("api.open-meteo.com", path, &body, error))
		return false;

	BString current;
	BString daily;
	if (!JsonSection(body.String(), "current", &current)
		|| !JsonSection(body.String(), "daily", &daily)) {
		*error = "Unexpected response";
		return false;
	}

	memset(weather, 0, sizeof(*weather));
	double value = 0;
	if (!JsonNumber(current.String(), "temperature_2m", &weather->temperature)
		|| !JsonNumber(current.String(), "weather_code", &value)) {
		*error = "No current weather in response";
		return false;
	}
	weather->code = (int32)value;
	JsonNumber(current.String(), "apparent_temperature", &weather->feelsLike);
	JsonNumber(current.String(), "relative_humidity_2m", &weather->humidity);
	JsonNumber(current.String(), "wind_speed_10m", &weather->wind);
	value = 1;
	JsonNumber(current.String(), "is_day", &value);
	weather->isDay = value != 0;
	weather->fahrenheit = settings.fahrenheit;

	double codes[kForecastDays];
	int days = JsonNumberArray(daily.String(), "weather_code", codes,
		kForecastDays);
	int highs = JsonNumberArray(daily.String(), "temperature_2m_max",
		weather->dayMax, kForecastDays);
	int lows = JsonNumberArray(daily.String(), "temperature_2m_min",
		weather->dayMin, kForecastDays);
	if (highs < days)
		days = highs;
	if (lows < days)
		days = lows;
	weather->days = days;

	BString times;
	const char* date = NULL;
	if (JsonSection(daily.String(), "time", &times))
		date = times.String();
	for (int i = 0; i < days; i++) {
		weather->dayCode[i] = (int32)codes[i];
		strcpy(weather->dayName[i], "---");
		if (date != NULL && (date = strchr(date, '"')) != NULL) {
			DayName(date + 1, weather->dayName[i]);
			snprintf(weather->dayDate[i], sizeof(weather->dayDate[i]), "%.10s",
				date + 1);
			date = strchr(date + 1, '"');
			if (date != NULL)
				date++;
		}
	}

	// The next 24 hours, for the graph. Optional: an answer without them
	// still gives the current weather and the days.
	BString hourly;
	if (JsonSection(body.String(), "hourly", &hourly)) {
		double precip[kForecastHours];
		int hours = JsonNumberArray(hourly.String(), "temperature_2m",
			weather->hourTemp, kForecastHours);
		int chances = JsonNumberArray(hourly.String(),
			"precipitation_probability", precip, kForecastHours);
		BString hourTimes;
		JsonSection(hourly.String(), "time", &hourTimes);
		// "2026-12-18T20:00": the hour is after the T.
		const char* p = hourTimes.String();
		int stamps = 0;
		while (stamps < hours && (p = strchr(p, 'T')) != NULL) {
			weather->hourOfDay[stamps++] = atoi(p + 1);
			p++;
		}
		if (stamps < hours)
			hours = stamps;
		for (int i = 0; i < hours; i++)
			weather->hourPrecip[i] = i < chances ? (int32)Round(precip[i]) : 0;
		weather->hours = hours;
	}
	return true;
}


// ---- the last good forecast, kept for offline use ---------------------------

// Plain text like the settings file. It is only used for the place and the
// unit it was fetched for, and not once it is older than the forecast reaches.
static const time_t kCacheMaxAge = kForecastDays * 24 * 3600;


static bool
CachePath(BPath* path)
{
	if (find_directory(B_USER_SETTINGS_DIRECTORY, path) != B_OK)
		return false;
	return path->Append("RWeather_cache") == B_OK;
}


static void
SaveCache(const Settings& settings, const Weather& weather, time_t updated)
{
	BPath path;
	if (!CachePath(&path))
		return;
	// Write a temporary file and rename it, so a half-written cache is never
	// read back.
	BString temporary(path.Path());
	temporary << ".tmp";
	FILE* file = fopen(temporary.String(), "w");
	if (file == NULL)
		return;
	fprintf(file, "lat=%.4f\nlon=%.4f\nunit=%c\nupdated=%ld\n"
		"temp=%.2f\nfeels=%.2f\nhumidity=%.2f\nwind=%.2f\ncode=%ld\n"
		"isday=%d\n", settings.latitude, settings.longitude,
		weather.fahrenheit ? 'F' : 'C', (long)updated, weather.temperature,
		weather.feelsLike, weather.humidity, weather.wind, (long)weather.code,
		weather.isDay ? 1 : 0);
	for (int i = 0; i < weather.days; i++) {
		fprintf(file, "day=%s,%ld,%.2f,%.2f\n",
			weather.dayDate[i][0] != '\0' ? weather.dayDate[i] : "-",
			(long)weather.dayCode[i], weather.dayMax[i], weather.dayMin[i]);
	}
	for (int i = 0; i < weather.hours; i++) {
		fprintf(file, "hour=%ld,%.2f,%ld\n", (long)weather.hourOfDay[i],
			weather.hourTemp[i], (long)weather.hourPrecip[i]);
	}
	bool ok = fclose(file) == 0;
	if (!ok || rename(temporary.String(), path.Path()) != 0)
		unlink(temporary.String());
}


static bool
LoadCache(const Settings& settings, Weather* weather, time_t* updated)
{
	BPath path;
	if (!CachePath(&path))
		return false;
	FILE* file = fopen(path.Path(), "r");
	if (file == NULL)
		return false;

	memset(weather, 0, sizeof(*weather));
	double latitude = 999;
	double longitude = 999;
	char unit = '?';
	long when = 0;
	bool haveTemperature = false;
	bool haveCode = false;
	char line[256];
	while (fgets(line, sizeof(line), file) != NULL) {
		line[strcspn(line, "\r\n")] = '\0';
		char* value = strchr(line, '=');
		if (value == NULL)
			continue;
		*value++ = '\0';
		if (strcmp(line, "lat") == 0)
			latitude = atof(value);
		else if (strcmp(line, "lon") == 0)
			longitude = atof(value);
		else if (strcmp(line, "unit") == 0)
			unit = value[0];
		else if (strcmp(line, "updated") == 0)
			when = atol(value);
		else if (strcmp(line, "temp") == 0) {
			weather->temperature = atof(value);
			haveTemperature = true;
		} else if (strcmp(line, "feels") == 0)
			weather->feelsLike = atof(value);
		else if (strcmp(line, "humidity") == 0)
			weather->humidity = atof(value);
		else if (strcmp(line, "wind") == 0)
			weather->wind = atof(value);
		else if (strcmp(line, "code") == 0) {
			weather->code = (int32)atol(value);
			haveCode = true;
		} else if (strcmp(line, "isday") == 0)
			weather->isDay = atoi(value) != 0;
		else if (strcmp(line, "day") == 0 && weather->days < kForecastDays) {
			char date[16];
			long code;
			double high;
			double low;
			if (sscanf(value, "%15[^,],%ld,%lf,%lf", date, &code, &high, &low)
					!= 4)
				continue;
			int i = weather->days++;
			weather->dayCode[i] = (int32)code;
			weather->dayMax[i] = high;
			weather->dayMin[i] = low;
			strcpy(weather->dayName[i], "---");
			if (strcmp(date, "-") != 0) {
				snprintf(weather->dayDate[i], sizeof(weather->dayDate[i]),
					"%.10s", date);
				DayName(date, weather->dayName[i]);
			}
		} else if (strcmp(line, "hour") == 0
			&& weather->hours < kForecastHours) {
			long hour;
			double temperature;
			long precip;
			if (sscanf(value, "%ld,%lf,%ld", &hour, &temperature, &precip) != 3)
				continue;
			int i = weather->hours++;
			weather->hourOfDay[i] = (int32)hour;
			weather->hourTemp[i] = temperature;
			weather->hourPrecip[i] = (int32)precip;
		}
	}
	fclose(file);

	weather->fahrenheit = unit == 'F';
	time_t age = time(NULL) - (time_t)when;
	if (!haveTemperature || !haveCode || when <= 0 || age > kCacheMaxAge
		|| fabs(latitude - settings.latitude) > 0.001
		|| fabs(longitude - settings.longitude) > 0.001
		|| weather->fahrenheit != settings.fahrenheit)
		return false;
	*updated = (time_t)when;
	return true;
}


// "3 h ago" and the like.
static BString
AgeText(time_t updated)
{
	long seconds = (long)(time(NULL) - updated);
	if (seconds < 0)
		seconds = 0;
	BString text;
	if (seconds < 60)
		text = "just now";
	else if (seconds < 3600)
		text << (int32)(seconds / 60) << " min ago";
	else if (seconds < 48 * 3600)
		text << (int32)(seconds / 3600) << " h ago";
	else
		text << (int32)(seconds / 86400) << " days ago";
	return text;
}


// How many days have passed, by the calendar of this machine, since the
// forecast was fetched: that many leading days of it are history now.
static int
DaysSince(time_t updated)
{
	struct tm then;
	struct tm now;
	time_t current = time(NULL);
	localtime_r(&updated, &then);
	localtime_r(&current, &now);
	then.tm_hour = now.tm_hour = 12;
	then.tm_min = now.tm_min = 0;
	then.tm_sec = now.tm_sec = 0;
	then.tm_isdst = now.tm_isdst = -1;
	double days = difftime(mktime(&now), mktime(&then)) / 86400.0;
	if (days <= 0)
		return 0;
	return (int)floor(days + 0.5);
}


// How many of a forecast's leading hours are past by now.
static int
HoursSince(time_t updated)
{
	long seconds = (long)(time(NULL) - updated);
	if (seconds <= 0)
		return 0;
	return (int)(seconds / 3600);
}


// ---- official weather alerts --------------------------------------------------

// Open-Meteo has no alerts. For South Korea the Korea Meteorological
// Administration (KMA) publishes the warnings in force on a public page that
// answers on plain HTTP and needs no key: a table of every warning in the
// country (kind, level, area, issued, in force from). The whole table is
// fetched and matched here against the place's own warning area, so the
// request carries no location at all. Elsewhere there is no keyless source
// reachable without TLS, and the menu says that alerts are not available.
//
// The match is by province (and the island areas KMA treats apart), found
// from the nearest of a few towns per province; a warning for part of the
// province, "경기도(수원, 성남)", counts for the whole of it.

struct Alert {
	char	kind[32];		// as KMA writes it: 호우, 강풍, 한파...
	char	level[16];		// 예비 (preliminary), 주의보 (advisory), 경보
	char	area[160];
	char	issued[24];		// 2026-12-18 16:10
	char	effective[48];	// 2026-12-19 밤(18~24시)
};

enum {
	kAlertsUnknown = 0,		// not checked yet
	kAlertsUnsupported,		// no alert source for this place
	kAlertsOK,
	kAlertsFailed
};

struct Alerts {
	int32	status;
	int32	count;
	Alert	alert[kMaxAlerts];
};

// The warning areas: what the area column of a warning that applies to the
// area contains (any of the |-separated words). The last three are islands
// that have warnings of their own.
static const char* const kAlertZones[] = {
	"서울", "인천", "경기", "강원", "충청북도|충북", "충청남도|충남",
	"대전", "세종", "전라북도|전북", "전라남도|전남|광주",
	"경상북도|경북", "대구", "경상남도|경남", "부산", "울산", "제주",
	"울릉도|독도", "흑산도|홍도", "서해5도"
};
static const int kAlertZoneCount = 19;
static const int kFirstIslandZone = 16;

struct AlertTown {
	float	latitude;
	float	longitude;
	int		zone;
};

static const AlertTown kAlertTowns[] = {
	{ 37.57f, 126.98f, 0 },
	{ 37.46f, 126.70f, 1 }, { 37.75f, 126.49f, 1 },
	{ 37.26f, 127.03f, 2 }, { 37.66f, 126.83f, 2 }, { 37.74f, 127.05f, 2 },
	{ 37.42f, 127.13f, 2 }, { 36.99f, 127.09f, 2 }, { 37.76f, 126.78f, 2 },
	{ 37.27f, 127.44f, 2 }, { 37.83f, 127.51f, 2 }, { 37.32f, 126.83f, 2 },
	{ 38.10f, 127.07f, 2 }, { 37.49f, 127.49f, 2 }, { 37.89f, 127.20f, 2 },
	{ 37.88f, 127.73f, 3 }, { 37.34f, 127.92f, 3 }, { 37.75f, 128.88f, 3 },
	{ 38.21f, 128.59f, 3 }, { 37.52f, 129.11f, 3 }, { 37.16f, 128.99f, 3 },
	{ 38.15f, 127.31f, 3 }, { 37.69f, 127.89f, 3 }, { 37.18f, 128.46f, 3 },
	{ 38.07f, 128.17f, 3 },
	{ 36.64f, 127.49f, 4 }, { 36.99f, 127.93f, 4 }, { 37.13f, 128.19f, 4 },
	{ 36.49f, 127.73f, 4 }, { 36.17f, 127.78f, 4 },
	{ 36.81f, 127.15f, 5 }, { 36.45f, 127.12f, 5 }, { 36.33f, 126.61f, 5 },
	{ 36.78f, 126.45f, 5 }, { 36.19f, 127.10f, 5 }, { 36.60f, 126.66f, 5 },
	{ 36.75f, 126.30f, 5 }, { 36.79f, 127.00f, 5 },
	{ 36.35f, 127.38f, 6 },
	{ 36.48f, 127.29f, 7 },
	{ 35.82f, 127.15f, 8 }, { 35.97f, 126.74f, 8 }, { 35.95f, 126.96f, 8 },
	{ 35.57f, 126.86f, 8 }, { 35.42f, 127.39f, 8 }, { 36.01f, 127.66f, 8 },
	{ 35.44f, 126.70f, 8 },
	{ 35.16f, 126.85f, 9 }, { 34.81f, 126.39f, 9 }, { 34.76f, 127.66f, 9 },
	{ 34.95f, 127.49f, 9 }, { 35.02f, 126.71f, 9 }, { 34.57f, 126.60f, 9 },
	{ 34.31f, 126.76f, 9 }, { 35.28f, 126.51f, 9 }, { 34.61f, 127.28f, 9 },
	{ 34.49f, 126.26f, 9 },
	{ 36.02f, 129.34f, 10 }, { 36.57f, 128.73f, 10 }, { 36.12f, 128.34f, 10 },
	{ 35.86f, 129.22f, 10 }, { 36.81f, 128.62f, 10 }, { 36.41f, 128.16f, 10 },
	{ 36.14f, 128.11f, 10 }, { 36.99f, 129.40f, 10 }, { 36.42f, 129.37f, 10 },
	{ 36.59f, 128.19f, 10 }, { 36.44f, 129.06f, 10 },
	{ 35.87f, 128.60f, 11 },
	{ 35.23f, 128.68f, 12 }, { 35.18f, 128.11f, 12 }, { 35.23f, 128.89f, 12 },
	{ 34.85f, 128.43f, 12 }, { 35.69f, 127.91f, 12 }, { 35.50f, 128.75f, 12 },
	{ 34.88f, 128.62f, 12 }, { 35.07f, 127.75f, 12 }, { 35.57f, 128.17f, 12 },
	{ 35.18f, 129.08f, 13 }, { 35.24f, 129.22f, 13 },
	{ 35.54f, 129.31f, 14 },
	{ 33.50f, 126.53f, 15 }, { 33.25f, 126.56f, 15 }, { 33.46f, 126.93f, 15 },
	{ 33.29f, 126.16f, 15 },
	{ 37.48f, 130.90f, 16 },
	{ 34.68f, 125.43f, 17 },
	{ 37.97f, 124.71f, 18 }, { 37.66f, 125.70f, 18 }
};

// Farther than this from every town: not in South Korea.
static const double kAlertTownRange = 60.0;	// km


// The warning area of a place, or -1 where no alert source covers it.
static int
AlertZone(double latitude, double longitude)
{
	if (latitude < 32.8 || latitude > 38.9 || longitude < 124.0
		|| longitude > 131.5)
		return -1;
	int zone = -1;
	double best = kAlertTownRange;
	for (size_t i = 0; i < sizeof(kAlertTowns) / sizeof(kAlertTowns[0]); i++) {
		double dy = (latitude - kAlertTowns[i].latitude) * 111.0;
		double dx = (longitude - kAlertTowns[i].longitude) * 111.0
			* cos(latitude * M_PI / 180.0);
		double distance = sqrt(dx * dx + dy * dy);
		if (distance < best) {
			best = distance;
			zone = kAlertTowns[i].zone;
		}
	}
	return zone;
}


// True if one of the |-separated words of kAlertZones[zone] is in text.
static bool
ZoneNamed(int zone, const char* text)
{
	BString words(kAlertZones[zone]);
	int32 start = 0;
	while (start <= words.Length()) {
		int32 end = words.FindFirst('|', start);
		if (end < 0)
			end = words.Length();
		BString word;
		words.CopyInto(word, start, end - start);
		if (word.Length() > 0 && strstr(text, word.String()) != NULL)
			return true;
		start = end + 1;
	}
	return false;
}


// The area column lists areas separated by commas, some with their parts in
// parentheses: "경기도(수원, 성남), 서울동남권, 남해동부앞바다(부산앞바다)".
static bool
AlertCoversZone(const char* area, int zone)
{
	const char* p = area;
	while (*p != '\0') {
		// One top-level part.
		const char* start = p;
		int depth = 0;
		for (; *p != '\0'; p++) {
			if (*p == '(')
				depth++;
			else if (*p == ')' && depth > 0)
				depth--;
			else if (*p == ',' && depth == 0)
				break;
		}
		BString part(start, p - start);
		part.Trim();
		if (*p == ',')
			p++;

		// Sea areas are for ships.
		if (part.FindFirst("바다") >= 0 || part.FindFirst("해상") >= 0)
			continue;
		// An island area belongs to its island only, even when it is written
		// as part of a province: "전남광주통합시(흑산도.홍도)".
		int island = -1;
		if (part.FindFirst("제외") < 0) {
			for (int i = kFirstIslandZone; i < kAlertZoneCount; i++) {
				if (ZoneNamed(i, part.String()))
					island = i;
			}
		}
		if (island >= 0) {
			if (island == zone)
				return true;
			continue;
		}
		// Otherwise by the name before the parentheses.
		int32 open = part.FindFirst('(');
		if (open >= 0)
			part.Truncate(open);
		if (ZoneNamed(zone, part.String()))
			return true;
	}
	return false;
}


// Copies at most size - 1 bytes, not cutting a UTF-8 character in two.
static void
CopyText(char* destination, size_t size, const char* source)
{
	size_t length = strlen(source);
	if (length >= size) {
		length = size - 1;
		while (length > 0 && ((unsigned char)source[length] & 0xc0) == 0x80)
			length--;
	}
	memcpy(destination, source, length);
	destination[length] = '\0';
}


// The text of an HTML fragment: tags dropped, the common entities decoded,
// white space collapsed.
static void
HtmlText(const char* start, const char* end, BString* out)
{
	out->SetTo("");
	bool space = false;
	for (const char* p = start; p < end; p++) {
		if (*p == '<') {
			const char* close = strchr(p, '>');
			if (close == NULL || close >= end)
				break;
			p = close;
			continue;
		}
		const char* text = NULL;
		char c[2];
		c[0] = *p;
		c[1] = '\0';
		if (*p == '&') {
			static const char* const kEntities[] = {
				"&amp;", "&", "&lt;", "<", "&gt;", ">", "&nbsp;", " ",
				"&middot;", "\xc2\xb7", "&quot;", "\"", "&#39;", "'"
			};
			for (int i = 0; i < 14; i += 2) {
				size_t length = strlen(kEntities[i]);
				if (p + length <= end && strncmp(p, kEntities[i], length) == 0) {
					text = kEntities[i + 1];
					p += length - 1;
					break;
				}
			}
		}
		if (text == NULL)
			text = c;
		if (text[0] == ' ' || text[0] == '\t' || text[0] == '\n'
			|| text[0] == '\r') {
			space = out->Length() > 0;
			continue;
		}
		if (space)
			out->Append(" ");
		space = false;
		out->Append(text);
	}
}


// Reads KMA's table of the warnings in force and keeps those for the zone.
// False if the page is not what was expected.
static bool
ParseKmaAlerts(const char* html, int zone, Alerts* alerts)
{
	alerts->count = 0;
	const char* table = strstr(html, "id=\"current-warnings\"");
	if (table == NULL) {
		// With no warning in force there may be no table at all; the page
		// itself must still be the warnings page.
		return strstr(html, "기상특보") != NULL;
	}
	const char* tableEnd = strstr(table, "</table>");
	if (tableEnd == NULL)
		return false;
	const char* p = strstr(table, "<tbody");
	if (p == NULL || p > tableEnd)
		return true;

	while ((p = strstr(p, "<tr")) != NULL && p < tableEnd) {
		const char* rowEnd = strstr(p, "</tr>");
		if (rowEnd == NULL || rowEnd > tableEnd)
			break;
		BString cell[5];
		int cells = 0;
		const char* q = p;
		while (cells < 5) {
			const char* td = strstr(q, "<td");
			if (td == NULL || td > rowEnd)
				break;
			const char* content = strchr(td, '>');
			const char* close = content != NULL ? strstr(content, "</td>")
				: NULL;
			if (close == NULL || close > rowEnd)
				break;
			HtmlText(content + 1, close, &cell[cells++]);
			q = close + 5;
		}
		p = rowEnd + 5;
		if (cells < 5 || !AlertCoversZone(cell[2].String(), zone))
			continue;
		if (alerts->count >= kMaxAlerts)
			break;
		Alert& alert = alerts->alert[alerts->count++];
		CopyText(alert.kind, sizeof(alert.kind), cell[0].String());
		CopyText(alert.level, sizeof(alert.level), cell[1].String());
		CopyText(alert.area, sizeof(alert.area), cell[2].String());
		CopyText(alert.issued, sizeof(alert.issued), cell[3].String());
		CopyText(alert.effective, sizeof(alert.effective), cell[4].String());
	}
	return true;
}


static void
FetchAlerts(const Settings& settings, Alerts* alerts)
{
	memset(alerts, 0, sizeof(*alerts));
	int zone = AlertZone(settings.latitude, settings.longitude);
	if (zone < 0) {
		alerts->status = kAlertsUnsupported;
		return;
	}
	BString body;
	BString error;
	if (HttpGet("www.weather.go.kr", "/w/wnuri-fct2021/weather/warning.do",
			&body, &error)
		&& ParseKmaAlerts(body.String(), zone, alerts))
		alerts->status = kAlertsOK;
	else {
		alerts->count = 0;
		alerts->status = kAlertsFailed;
	}
}


static const char*
AlertKindName(const char* kind)
{
	static const char* const kKinds[] = {
		"호우", "Heavy rain", "대설", "Heavy snow", "강풍", "Strong wind",
		"풍랑", "High seas", "태풍", "Typhoon", "한파", "Cold wave",
		"폭염", "Heat wave", "건조", "Dry air", "황사", "Yellow dust",
		"폭풍해일", "Storm surge", "지진해일", "Tsunami", "안개", "Fog"
	};
	for (size_t i = 0; i < sizeof(kKinds) / sizeof(kKinds[0]); i += 2) {
		if (strcmp(kind, kKinds[i]) == 0)
			return kKinds[i + 1];
	}
	return kind;
}


// "Heavy rain warning", "Strong wind advisory", "Cold wave (preliminary)".
static BString
AlertTitle(const Alert& alert)
{
	BString title(AlertKindName(alert.kind));
	if (strcmp(alert.level, "경보") == 0)
		title << " warning";
	else if (strcmp(alert.level, "주의보") == 0)
		title << " advisory";
	else if (strcmp(alert.level, "예비") == 0)
		title << " (preliminary)";
	else if (alert.level[0] != '\0')
		title << " " << alert.level;
	return title;
}


// What makes one alert different from another: a warning raised from
// advisory, or issued again, is a new one.
static BString
AlertKey(const Alert& alert)
{
	BString key;
	key << alert.kind << "|" << alert.level << "|" << alert.area << "|"
		<< alert.issued;
	return key;
}


// The alerts already announced, one key per line, so that a restart of the
// item (or of the machine) does not announce them again.
static bool
SeenAlertsPath(BPath* path)
{
	if (find_directory(B_USER_SETTINGS_DIRECTORY, path) != B_OK)
		return false;
	return path->Append("RWeather_alerts") == B_OK;
}


// Sends a notification for each alert not announced before, and remembers
// the alerts now in force.
static void
AnnounceNewAlerts(const Alerts& alerts, const char* place)
{
	BPath path;
	if (!SeenAlertsPath(&path))
		return;
	BString seen("\n");
	FILE* file = fopen(path.Path(), "r");
	if (file != NULL) {
		char line[512];
		while (fgets(line, sizeof(line), file) != NULL)
			seen << line;
		fclose(file);
	}

	BString current;
	for (int i = 0; i < alerts.count; i++) {
		const Alert& alert = alerts.alert[i];
		BString key = AlertKey(alert);
		current << key << "\n";
		BString line("\n");
		line << key << "\n";
		if (seen.FindFirst(line) >= 0)
			continue;

		BString title("Weather alert: ");
		title << AlertTitle(alert);
		BString content(alert.area);
		if (place != NULL && place[0] != '\0')
			content << " (" << place << ")";
		if (alert.effective[0] != '\0')
			content << "\nFrom " << alert.effective;
		content << "\nKorea Meteorological Administration";
		BNotification notification(B_IMPORTANT_NOTIFICATION);
		notification.SetGroup("R Weather");
		notification.SetTitle(title);
		notification.SetContent(content);
		notification.SetMessageID(key);
		notification.Send();
	}

	if (current == seen.String() + 1)
		return;
	file = fopen(path.Path(), "w");
	if (file != NULL) {
		fputs(current.String(), file);
		fclose(file);
	}
}


// ---- power: on battery or on AC ---------------------------------------------

// From headers/private/device/power_managment.h, as in R Battery.
enum {
	kGetBatteryInfo = B_DEVICE_OP_CODES_END + 20002
};

struct acpi_status_info {
	uint32	state;
	uint32	current_rate;
	uint32	capacity;
	uint32	voltage;
};

static const uint32 kBatteryDischarging = 0x01;


// True if any ACPI battery is discharging. No battery, or a battery that is
// charging or full, counts as AC. /dev/power/acpi_ac is not read: a read on
// it blocks, and this runs on Deskbar's window thread.
static bool
OnBatteryPower()
{
	for (int index = 0; index < 4; index++) {
		char path[64];
		snprintf(path, sizeof(path), "/dev/power/acpi_battery/%d", index);
		int fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			continue;

		acpi_status_info status;
		memset(&status, 0, sizeof(status));
		int32 state = -1;
		if (ioctl(fd, kGetBatteryInfo, &status, sizeof(status)) == 0)
			state = (int32)status.state;
		else {
			// Older drivers only answer read() with a short text report.
			char buffer[1024];
			ssize_t got = read(fd, buffer, sizeof(buffer) - 1);
			if (got > 0) {
				buffer[got] = '\0';
				const char* p = strstr(buffer, "State ");
				if (p != NULL)
					state = (int32)atol(p + 6);
			}
		}
		close(fd);
		if (state >= 0 && (state & kBatteryDischarging) != 0)
			return true;
	}
	return false;
}


struct FetchJob {
	Settings	settings;
	BMessenger	target;
};


static int32
fetch_thread(void* data)
{
	FetchJob* job = (FetchJob*)data;
	Weather weather;
	BString error;

	BMessage reply(kMsgWeather);
	if (FetchWeather(job->settings, &weather, &error))
		reply.AddData("weather", B_RAW_TYPE, &weather, sizeof(weather));
	else
		reply.AddString("error", error.String());
	Alerts alerts;
	FetchAlerts(job->settings, &alerts);
	reply.AddData("alerts", B_RAW_TYPE, &alerts, sizeof(alerts));
	job->target.SendMessage(&reply);

	delete job;
	return 0;
}


// ---- the next 24 hours, drawn in the menu --------------------------------------

static const rgb_color kTemperatureColor = { 214, 84, 36, 255 };
static const rgb_color kPrecipColor = { 84, 140, 222, 255 };
static const float kHourWidth = 12.0f;


// A menu item that is a small graph: the temperature as a line over bars of
// the chance of precipitation, with the hours of the day below.
class HourlyGraphItem : public BMenuItem {
public:
						HourlyGraphItem(const Weather& weather, int first);

protected:
	virtual void		GetContentSize(float* width, float* height);
	virtual void		DrawContent();

private:
	Weather				fWeather;
	int					fFirst;
};


HourlyGraphItem::HourlyGraphItem(const Weather& weather, int first)
	:
	BMenuItem("Next 24 hours", NULL),
	fWeather(weather),
	fFirst(first)
{
	SetEnabled(false);
}


void
HourlyGraphItem::GetContentSize(float* width, float* height)
{
	if (width != NULL)
		*width = kHourWidth * kForecastHours + 4.0f;
	if (height != NULL)
		*height = 96.0f;
}


static rgb_color
MixColor(rgb_color a, rgb_color b, float amount)
{
	rgb_color mixed;
	mixed.red = (uint8)(a.red + (b.red - a.red) * amount);
	mixed.green = (uint8)(a.green + (b.green - a.green) * amount);
	mixed.blue = (uint8)(a.blue + (b.blue - a.blue) * amount);
	mixed.alpha = 255;
	return mixed;
}


void
HourlyGraphItem::DrawContent()
{
	BMenu* menu = Menu();
	if (menu == NULL)
		return;
	int count = fWeather.hours - fFirst;
	if (count < 1)
		return;

	menu->PushState();
	rgb_color background = ui_color(B_MENU_BACKGROUND_COLOR);
	rgb_color text = ui_color(B_MENU_ITEM_TEXT_COLOR);
	rgb_color dim = MixColor(text, background, 0.45f);
	menu->SetLowColor(background);
	menu->SetDrawingMode(B_OP_OVER);

	BFont font(be_plain_font);
	font.SetSize(be_plain_font->Size() * 0.85f);
	menu->SetFont(&font);
	font_height fh;
	font.GetHeight(&fh);
	float lineHeight = ceil(fh.ascent + fh.descent);

	BPoint origin = ContentLocation();
	float left = origin.x + 2.0f;
	float top = origin.y + 2.0f;

	// Title line, with the legend on the right.
	int first = fFirst;
	double high = fWeather.hourTemp[first];
	double low = high;
	int highAt = first;
	int lowAt = first;
	int wettest = 0;
	for (int i = first; i < fWeather.hours; i++) {
		if (fWeather.hourTemp[i] > high) {
			high = fWeather.hourTemp[i];
			highAt = i;
		}
		if (fWeather.hourTemp[i] < low) {
			low = fWeather.hourTemp[i];
			lowAt = i;
		}
		if (fWeather.hourPrecip[i] > wettest)
			wettest = fWeather.hourPrecip[i];
	}
	menu->SetHighColor(text);
	menu->DrawString("Next 24 hours", BPoint(left, top + fh.ascent));

	BString legend;
	legend << "Precipitation " << (int32)wettest << "% max";
	float right = left + kHourWidth * kForecastHours;
	float legendX = right - font.StringWidth(legend.String());
	menu->SetHighColor(dim);
	menu->DrawString(legend.String(), BPoint(legendX, top + fh.ascent));
	menu->SetHighColor(kPrecipColor);
	menu->FillRect(BRect(legendX - 10, top + fh.ascent - 7, legendX - 4,
		top + fh.ascent));

	// The plot: bars from the baseline, the line over them.
	float plotTop = top + lineHeight + 4.0f;
	float plotBottom = origin.y + 96.0f - lineHeight - 4.0f;
	float plotHeight = plotBottom - plotTop;

	menu->SetHighColor(MixColor(text, background, 0.85f));
	menu->StrokeLine(BPoint(left, plotTop + plotHeight / 2),
		BPoint(right, plotTop + plotHeight / 2), B_MIXED_COLORS);
	menu->SetHighColor(dim);
	menu->StrokeLine(BPoint(left, plotBottom), BPoint(right, plotBottom));

	menu->SetHighColor(kPrecipColor);
	for (int i = 0; i < count; i++) {
		int chance = fWeather.hourPrecip[first + i];
		if (chance <= 0)
			continue;
		float x = left + i * kHourWidth;
		float height = plotHeight * chance / 100.0f;
		if (height < 1.0f)
			height = 1.0f;
		menu->FillRect(BRect(x + 2, plotBottom - height, x + kHourWidth - 3,
			plotBottom - 1));
	}

	// Room above and below the line for the high and low labels.
	double range = high - low;
	if (range < 2.0)
		range = 2.0;
	double middle = (high + low) / 2;
	float lineTop = plotTop + lineHeight + 1;
	float lineHeightRange = plotHeight - 2 * lineHeight - 2;
	BPoint points[kForecastHours];
	for (int i = 0; i < count; i++) {
		double value = fWeather.hourTemp[first + i];
		float y = lineTop + lineHeightRange
			* (float)(0.5 - (value - middle) / range);
		points[i] = BPoint(left + i * kHourWidth + kHourWidth / 2 - 0.5f, y);
	}
	menu->SetHighColor(kTemperatureColor);
	menu->SetPenSize(2.0f);
	if (count > 1)
		menu->StrokePolygon(points, count, false);
	menu->SetPenSize(1.0f);
	menu->FillEllipse(points[0], 2.5f, 2.5f);

	// High above its point, low below its point.
	menu->SetHighColor(text);
	for (int pass = 0; pass < 2; pass++) {
		int at = pass == 0 ? highAt : lowAt;
		if (pass == 1 && lowAt == highAt)
			break;
		BString label;
		label << (int32)Round(fWeather.hourTemp[at]) << DEGREE;
		float width = font.StringWidth(label.String());
		BPoint point = points[at - first];
		float x = point.x - width / 2;
		if (x < left)
			x = left;
		if (x + width > right)
			x = right - width;
		float y = pass == 0 ? point.y - 4 : point.y + 4 + fh.ascent;
		menu->DrawString(label.String(), BPoint(x, y));
	}

	// Hours of the day, every three.
	menu->SetHighColor(dim);
	float labelY = plotBottom + 3 + fh.ascent;
	for (int i = 0; i < count; i++) {
		int hour = fWeather.hourOfDay[first + i];
		if (hour % 3 != 0)
			continue;
		char label[8];
		snprintf(label, sizeof(label), "%02d", hour);
		float width = font.StringWidth(label);
		float x = left + i * kHourWidth + kHourWidth / 2 - width / 2;
		if (x < left)
			x = left;
		menu->StrokeLine(BPoint(left + i * kHourWidth + kHourWidth / 2,
			plotBottom), BPoint(left + i * kHourWidth + kHourWidth / 2,
			plotBottom + 2));
		menu->DrawString(label, BPoint(x, labelY));
	}

	menu->PopState();
}


// ---- location search window ---------------------------------------------------

struct SearchJob {
	BString		query;
	BMessenger	target;
};


static int32
search_thread(void* data)
{
	SearchJob* job = (SearchJob*)data;

	BString path("/v1/search?count=10&language=en&format=json&name=");
	UrlEncode(job->query.String(), &path);

	BMessage reply(kMsgSearchDone);
	BString body;
	BString error;
	BString results;
	if (!HttpGet("geocoding-api.open-meteo.com", path.String(), &body,
			&error)) {
		reply.AddString("error", error.String());
	} else if (JsonSection(body.String(), "results", &results)) {
		// Walk the array one top-level object at a time.
		const char* p = results.String() + 1;
		int count = 0;
		while (count < kMaxResults && (p = strchr(p, '{')) != NULL) {
			const char* end = SkipContainer(p);
			BString object(p, end - p);
			p = end;

			BString name;
			BString admin;
			BString country;
			double latitude;
			double longitude;
			if (!JsonString(object.String(), "name", &name)
				|| !JsonNumber(object.String(), "latitude", &latitude)
				|| !JsonNumber(object.String(), "longitude", &longitude))
				continue;
			JsonString(object.String(), "admin1", &admin);
			JsonString(object.String(), "country", &country);

			BString label(name);
			if (admin.Length() > 0 && admin != name)
				label << ", " << admin;
			if (country.Length() > 0)
				label << ", " << country;

			reply.AddString("name", name.String());
			reply.AddString("label", label.String());
			reply.AddDouble("latitude", latitude);
			reply.AddDouble("longitude", longitude);
			count++;
		}
	}
	job->target.SendMessage(&reply);

	delete job;
	return 0;
}


class LocationWindow : public BWindow {
public:
						LocationWindow(BMessenger target);
	virtual				~LocationWindow();

	virtual void		MessageReceived(BMessage* message);

private:
	void				StartSearch();

	BMessenger			fTarget;
	BTextControl*		fQuery;
	BButton*			fSearch;
	BButton*			fOK;
	BListView*			fList;
	BStringView*		fStatus;
	BMessage			fResults;
	thread_id			fThread;
};


LocationWindow::LocationWindow(BMessenger target)
	:
	BWindow(BRect(0, 0, 380, 300), "Weather location", B_TITLED_WINDOW,
		B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS | B_ASYNCHRONOUS_CONTROLS),
	fTarget(target),
	fThread(-1)
{
	fQuery = new BTextControl("query", "City:", "", new BMessage(kMsgSearch));
	fSearch = new BButton("search", "Search", new BMessage(kMsgSearch));
	fList = new BListView("results");
	fList->SetSelectionMessage(new BMessage('selc'));
	fList->SetInvocationMessage(new BMessage(kMsgPick));
	BScrollView* scroll = new BScrollView("scroll", fList, 0, false, true);
	fStatus = new BStringView("status", "Search for a city by name.");
	BButton* cancel = new BButton("cancel", "Cancel",
		new BMessage(B_QUIT_REQUESTED));
	fOK = new BButton("ok", "OK", new BMessage(kMsgPick));
	fOK->SetEnabled(false);

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_DEFAULT_SPACING)
		.SetInsets(B_USE_WINDOW_SPACING)
		.AddGroup(B_HORIZONTAL)
			.Add(fQuery)
			.Add(fSearch)
		.End()
		.Add(scroll, 1.0f)
		.Add(fStatus)
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(cancel)
			.Add(fOK)
		.End();

	scroll->SetExplicitMinSize(BSize(340, 160));
	fQuery->MakeFocus(true);
	CenterOnScreen();
}


LocationWindow::~LocationWindow()
{
	// The search thread runs code from this add-on; it must be gone before
	// Deskbar can unload the image.
	if (fThread >= 0) {
		status_t result;
		wait_for_thread(fThread, &result);
	}
	for (int32 i = fList->CountItems() - 1; i >= 0; i--)
		delete fList->RemoveItem(i);
}


void
LocationWindow::StartSearch()
{
	BString query(fQuery->Text());
	query.Trim();
	if (query.Length() == 0)
		return;
	if (fThread >= 0) {
		thread_info info;
		if (get_thread_info(fThread, &info) == B_OK)
			return;
	}

	SearchJob* job = new SearchJob;
	job->query = query;
	job->target = BMessenger(this);
	fThread = spawn_thread(search_thread, "rweather search",
		B_NORMAL_PRIORITY, job);
	if (fThread < 0) {
		delete job;
		return;
	}
	fSearch->SetEnabled(false);
	fStatus->SetText("Searching...");
	resume_thread(fThread);
}


void
LocationWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgSearch:
			StartSearch();
			break;

		case kMsgSearchDone:
		{
			fSearch->SetEnabled(true);
			for (int32 i = fList->CountItems() - 1; i >= 0; i--)
				delete fList->RemoveItem(i);
			fResults = *message;
			fOK->SetEnabled(false);

			const char* error;
			if (message->FindString("error", &error) == B_OK) {
				fStatus->SetText(error);
				break;
			}
			const char* label;
			for (int32 i = 0;
					message->FindString("label", i, &label) == B_OK; i++)
				fList->AddItem(new BStringItem(label));
			if (fList->CountItems() == 0)
				fStatus->SetText("No place found.");
			else {
				fStatus->SetText("Pick a place and press OK.");
				fList->Select(0);
			}
			break;
		}

		case 'selc':
			fOK->SetEnabled(fList->CurrentSelection() >= 0);
			break;

		case kMsgPick:
		{
			int32 index = fList->CurrentSelection();
			const char* name;
			double latitude;
			double longitude;
			if (index < 0
				|| fResults.FindString("name", index, &name) != B_OK
				|| fResults.FindDouble("latitude", index, &latitude) != B_OK
				|| fResults.FindDouble("longitude", index, &longitude)
					!= B_OK)
				break;
			BMessage location(kMsgSetLocation);
			location.AddString("name", name);
			location.AddDouble("latitude", latitude);
			location.AddDouble("longitude", longitude);
			fTarget.SendMessage(&location);
			PostMessage(B_QUIT_REQUESTED);
			break;
		}

		default:
			BWindow::MessageReceived(message);
	}
}


// ---- the tray view ------------------------------------------------------------

class WeatherView : public BView {
public:
						WeatherView(BRect frame);
						WeatherView(BMessage* archive);
	virtual				~WeatherView();

	static BArchivable*	Instantiate(BMessage* archive);
	virtual status_t	Archive(BMessage* archive, bool deep = true) const;

	virtual void		AttachedToWindow();
	virtual void		DetachedFromWindow();
	virtual void		Draw(BRect updateRect);
	virtual void		MouseDown(BPoint where);
	virtual void		MessageReceived(BMessage* message);
	virtual void		GetPreferredSize(float* width, float* height);

private:
	void				Init();
	void				StartFetch();
	bool				Offline() const;
	BString				UpdatedText() const;
	void				UpdateToolTip();
	void				ShowMenu(BPoint where);
	void				CloseLocationWindow();
	void				RemoveFromDeskbar();
	BString				FormatTemperature(double value) const;

	void				DrawGlyph(BRect box);
	void				DrawCloud(float x, float y, rgb_color fill,
							rgb_color edge);
	void				DrawSun(float x, float y, float radius);
	void				DrawMoon(float x, float y, float radius);
	void				DrawAlertMark(BRect box);

	Settings			fSettings;
	Weather				fWeather;
	Alerts				fAlerts;
	bool				fValid;
	BString				fError;
	bigtime_t			fLastAttempt;
	bigtime_t			fLastSuccess;
	time_t				fUpdatedAt;
	bool				fOnBattery;
	thread_id			fThread;
	BMessageRunner*		fRunner;
	BMessenger			fLocationWindow;
};


WeatherView::WeatherView(BRect frame)
	:
	BView(frame, REPLICANT_NAME, B_FOLLOW_NONE, B_WILL_DRAW)
{
	Init();
}


WeatherView::WeatherView(BMessage* archive)
	:
	BView(archive)
{
	Init();
}


void
WeatherView::Init()
{
	LoadSettings(&fSettings);
	memset(&fWeather, 0, sizeof(fWeather));
	memset(&fAlerts, 0, sizeof(fAlerts));
	fAlerts.status = kAlertsUnknown;
	fValid = false;
	fLastAttempt = 0;
	fLastSuccess = 0;
	fUpdatedAt = 0;
	fOnBattery = false;
	fThread = -1;
	fRunner = NULL;
	SetViewColor(B_TRANSPARENT_COLOR);

	// Show the last good forecast at once; AttachedToWindow() refreshes it.
	time_t updated;
	if (LoadCache(fSettings, &fWeather, &updated)) {
		fValid = true;
		fUpdatedAt = updated;
	}
}


WeatherView::~WeatherView()
{
	delete fRunner;
	CloseLocationWindow();
	// The fetch thread runs code from this add-on, and Deskbar unloads the
	// image right after deleting the view. The socket timeouts bound the wait.
	if (fThread >= 0) {
		status_t result;
		wait_for_thread(fThread, &result);
	}
}


BArchivable*
WeatherView::Instantiate(BMessage* archive)
{
	if (!validate_instantiation(archive, REPLICANT_NAME))
		return NULL;
	return new WeatherView(archive);
}


status_t
WeatherView::Archive(BMessage* archive, bool deep) const
{
	status_t status = BView::Archive(archive, deep);
	if (status == B_OK)
		status = archive->AddString("add_on", APP_SIGNATURE);
	if (status == B_OK)
		status = archive->AddString("class", REPLICANT_NAME);
	return status;
}


void
WeatherView::AttachedToWindow()
{
	BView::AttachedToWindow();

	if (Parent() != NULL)
		SetLowColor(Parent()->ViewColor());
	else
		SetLowColor(ui_color(B_MENU_BACKGROUND_COLOR));

	BFont font;
	GetFont(&font);
	font.SetSize(11.0f);
	font.SetFace(B_BOLD_FACE);
	SetFont(&font);

	fOnBattery = OnBatteryPower();
	UpdateToolTip();
	StartFetch();

	BMessage tick(kMsgTick);
	fRunner = new BMessageRunner(BMessenger(this), &tick, kTickInterval);
}


void
WeatherView::DetachedFromWindow()
{
	delete fRunner;
	fRunner = NULL;
	CloseLocationWindow();
}


void
WeatherView::CloseLocationWindow()
{
	BLooper* looper = NULL;
	fLocationWindow.Target(&looper);
	if (looper == NULL)
		return;
	// Quit() from another thread waits for the window's thread to finish,
	// so the window is gone before the add-on image can be unloaded.
	if (looper->Lock())
		looper->Quit();
	fLocationWindow = BMessenger();
}


void
WeatherView::StartFetch()
{
	if (fThread >= 0) {
		thread_info info;
		if (get_thread_info(fThread, &info) == B_OK)
			return;
	}

	FetchJob* job = new FetchJob;
	job->settings = fSettings;
	job->target = BMessenger(this);
	fThread = spawn_thread(fetch_thread, "rweather fetch",
		B_LOW_PRIORITY, job);
	if (fThread < 0) {
		delete job;
		return;
	}
	fLastAttempt = system_time();
	resume_thread(fThread);
}


// Showing an earlier forecast because the last refresh failed.
bool
WeatherView::Offline() const
{
	return fValid && fError.Length() > 0;
}


// "Updated 14:05" for a fresh reading; the age when it is old or offline.
BString
WeatherView::UpdatedText() const
{
	BString text("Updated ");
	if (Offline() || time(NULL) - fUpdatedAt >= 3600) {
		text << AgeText(fUpdatedAt);
		if (Offline())
			text << ", offline";
		return text;
	}
	char clock[16];
	struct tm local;
	localtime_r(&fUpdatedAt, &local);
	strftime(clock, sizeof(clock), "%H:%M", &local);
	text << clock;
	return text;
}


BString
WeatherView::FormatTemperature(double value) const
{
	BString text;
	text << (int32)Round(value) << DEGREE << (fWeather.fahrenheit ? "F" : "C");
	return text;
}


void
WeatherView::UpdateToolTip()
{
	BString tip(fSettings.name);
	if (fValid) {
		tip << "\n" << ConditionName(fWeather.code) << ", "
			<< FormatTemperature(fWeather.temperature);
		if (Offline() || time(NULL) - fUpdatedAt >= 3600)
			tip << "\n" << UpdatedText();
	} else if (fError.Length() > 0)
		tip << "\n" << fError;
	else
		tip << "\nUpdating...";
	if (fAlerts.count > 0) {
		tip << "\n" << AlertTitle(fAlerts.alert[0]);
		if (fAlerts.count > 1)
			tip << " (+" << (int32)(fAlerts.count - 1) << " more)";
	}
	SetToolTip(tip.String());
}


void
WeatherView::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgTick:
		{
			// On battery, refresh and retry less often.
			fOnBattery = OnBatteryPower();
			int factor = fOnBattery ? kBatteryFactor : 1;
			bigtime_t now = system_time();
			if (fValid && fError.Length() == 0) {
				if (now - fLastSuccess >= kRefreshInterval * factor)
					StartFetch();
			} else if (now - fLastAttempt >= kRetryInterval * factor)
				StartFetch();
			// The age shown in the tooltip moves on.
			if (Offline())
				UpdateToolTip();
			break;
		}

		case kMsgWeather:
		{
			const void* data;
			ssize_t size;
			const char* error;
			if (message->FindData("weather", B_RAW_TYPE, &data, &size) == B_OK
				&& size == sizeof(Weather)) {
				memcpy(&fWeather, data, sizeof(Weather));
				fValid = true;
				fError = "";
				fLastSuccess = system_time();
				fUpdatedAt = time(NULL);
				SaveCache(fSettings, fWeather, fUpdatedAt);
			} else if (message->FindString("error", &error) == B_OK) {
				// Keep showing the last good reading, marked offline with its
				// age; a transient failure should not blank the tray. The tick
				// retries sooner while fError is set.
				fError = error;
			}
			if (message->FindData("alerts", B_RAW_TYPE, &data, &size) == B_OK
				&& size == sizeof(Alerts)) {
				const Alerts* alerts = (const Alerts*)data;
				// A failed check keeps the alerts last seen.
				if (alerts->status != kAlertsFailed
					|| fAlerts.status != kAlertsOK) {
					memcpy(&fAlerts, alerts, sizeof(Alerts));
				}
				if (alerts->status == kAlertsOK)
					AnnounceNewAlerts(fAlerts, fSettings.name);
			}
			UpdateToolTip();
			Invalidate();
			break;
		}

		case kMsgRefresh:
			StartFetch();
			break;

		case kMsgCelsius:
		case kMsgFahrenheit:
		{
			bool fahrenheit = message->what == kMsgFahrenheit;
			if (fahrenheit != fSettings.fahrenheit) {
				fSettings.fahrenheit = fahrenheit;
				SaveSettings(fSettings);
				StartFetch();
			}
			break;
		}

		case kMsgLocation:
		{
			BLooper* looper = NULL;
			fLocationWindow.Target(&looper);
			if (looper != NULL) {
				BWindow* existing = dynamic_cast<BWindow*>(looper);
				if (existing != NULL && existing->Lock()) {
					existing->Activate();
					existing->Unlock();
				}
				break;
			}
			LocationWindow* window = new LocationWindow(BMessenger(this));
			fLocationWindow = BMessenger(window);
			window->Show();
			break;
		}

		case kMsgSetLocation:
		{
			const char* name;
			double latitude;
			double longitude;
			if (message->FindString("name", &name) != B_OK
				|| message->FindDouble("latitude", &latitude) != B_OK
				|| message->FindDouble("longitude", &longitude) != B_OK)
				break;
			fSettings.latitude = latitude;
			fSettings.longitude = longitude;
			strncpy(fSettings.name, name, sizeof(fSettings.name) - 1);
			fSettings.name[sizeof(fSettings.name) - 1] = '\0';
			SaveSettings(fSettings);
			fValid = false;
			fError = "";
			memset(&fAlerts, 0, sizeof(fAlerts));
			fAlerts.status = kAlertsUnknown;
			{
				// Back to a place seen before: its forecast may be cached.
				time_t updated;
				if (LoadCache(fSettings, &fWeather, &updated)) {
					fValid = true;
					fUpdatedAt = updated;
				}
			}
			UpdateToolTip();
			Invalidate();
			StartFetch();
			break;
		}

		case kMsgRemove:
			RemoveFromDeskbar();
			break;

		default:
			BView::MessageReceived(message);
	}
}


// Removing the item from inside Deskbar would unload this add-on while its
// own code is still on the stack, so launch the executable with --remove
// and let that separate team ask Deskbar instead.
void
WeatherView::RemoveFromDeskbar()
{
	image_info info;
	int32 cookie = 0;
	const char* address = (const char*)&fetch_thread;
	while (get_next_image_info(B_CURRENT_TEAM, &cookie, &info) == B_OK) {
		const char* text = (const char*)info.text;
		if (address < text || address >= text + info.text_size)
			continue;
		entry_ref ref;
		if (get_ref_for_path(info.name, &ref) == B_OK) {
			const char* argv[] = { "--remove", NULL };
			be_roster->Launch(&ref, 1, (char**)argv);
		}
		return;
	}
}


void
WeatherView::ShowMenu(BPoint where)
{
	BPopUpMenu* menu = new BPopUpMenu("weather", false, false);
	menu->SetFont(be_plain_font);

	BMenuItem* item;
	BString text(fSettings.name);
	menu->AddItem(item = new BMenuItem(text.String(), NULL));
	item->SetEnabled(false);

	if (fValid) {
		text = ConditionName(fWeather.code);
		text << ", " << FormatTemperature(fWeather.temperature);
		menu->AddItem(item = new BMenuItem(text.String(), NULL));
		item->SetEnabled(false);

		text = "Feels like ";
		text << FormatTemperature(fWeather.feelsLike);
		menu->AddItem(item = new BMenuItem(text.String(), NULL));
		item->SetEnabled(false);

		text = "Humidity ";
		text << (int32)Round(fWeather.humidity) << "%";
		menu->AddItem(item = new BMenuItem(text.String(), NULL));
		item->SetEnabled(false);

		text = "Wind ";
		text << (int32)Round(fWeather.wind)
			<< (fWeather.fahrenheit ? " mph" : " km/h");
		menu->AddItem(item = new BMenuItem(text.String(), NULL));
		item->SetEnabled(false);
	}

	// Alerts in force here, from the last check.
	if (fAlerts.count > 0) {
		menu->AddSeparatorItem();
		for (int i = 0; i < fAlerts.count; i++) {
			const Alert& alert = fAlerts.alert[i];
			text = "Alert: ";
			text << AlertTitle(alert) << ", " << alert.area;
			menu->AddItem(item = new BMenuItem(text.String(), NULL));
			item->SetEnabled(false);
			text = "    ";
			if (alert.effective[0] != '\0')
				text << "From " << alert.effective << ", ";
			text << "issued " << alert.issued;
			menu->AddItem(item = new BMenuItem(text.String(), NULL));
			item->SetEnabled(false);
		}
		if (fAlerts.status == kAlertsFailed) {
			menu->AddItem(item = new BMenuItem(
				"    Could not check for newer alerts", NULL));
			item->SetEnabled(false);
		}
	}

	if (fValid) {
		// The next 24 hours; a cached forecast starts with hours now past.
		int firstHour = HoursSince(fUpdatedAt);
		if (fWeather.hours - firstHour >= 2) {
			menu->AddSeparatorItem();
			menu->AddItem(new HourlyGraphItem(fWeather, firstHour));
		}

		// An old forecast starts with days that are past by now.
		int first = DaysSince(fUpdatedAt);
		if (first < fWeather.days) {
			menu->AddSeparatorItem();
			for (int i = first; i < fWeather.days; i++) {
				text = i == first ? "Today" : fWeather.dayName[i];
				text << "  " << ConditionName(fWeather.dayCode[i]) << "  "
					<< (int32)Round(fWeather.dayMax[i]) << DEGREE " / "
					<< (int32)Round(fWeather.dayMin[i]) << DEGREE;
				menu->AddItem(item = new BMenuItem(text.String(), NULL));
				item->SetEnabled(false);
			}
		}

		menu->AddSeparatorItem();
		menu->AddItem(item = new BMenuItem(UpdatedText().String(), NULL));
		item->SetEnabled(false);
	}
	if (fAlerts.count == 0 && fAlerts.status != kAlertsUnknown) {
		if (fAlerts.status == kAlertsOK)
			text = "No weather alerts (KMA)";
		else if (fAlerts.status == kAlertsFailed)
			text = "Weather alerts: could not be checked";
		else
			text = "Weather alerts: not available for this place";
		menu->AddItem(item = new BMenuItem(text.String(), NULL));
		item->SetEnabled(false);
	}
	if (fOnBattery) {
		menu->AddItem(item = new BMenuItem("On battery: updates hourly",
			NULL));
		item->SetEnabled(false);
	}
	if (fError.Length() > 0) {
		text = "Error: ";
		text << fError;
		menu->AddItem(item = new BMenuItem(text.String(), NULL));
		item->SetEnabled(false);
	} else if (!fValid) {
		menu->AddItem(item = new BMenuItem("Updating...", NULL));
		item->SetEnabled(false);
	}

	menu->AddSeparatorItem();
	menu->AddItem(new BMenuItem("Refresh", new BMessage(kMsgRefresh)));
	menu->AddItem(new BMenuItem("Location...", new BMessage(kMsgLocation)));
	menu->AddSeparatorItem();
	menu->AddItem(item = new BMenuItem("Celsius", new BMessage(kMsgCelsius)));
	item->SetMarked(!fSettings.fahrenheit);
	menu->AddItem(item = new BMenuItem("Fahrenheit",
		new BMessage(kMsgFahrenheit)));
	item->SetMarked(fSettings.fahrenheit);
	menu->AddSeparatorItem();
	menu->AddItem(new BMenuItem("Remove from Deskbar",
		new BMessage(kMsgRemove)));
	menu->SetTargetForItems(this);

	// Asynchronous, so Deskbar's window thread keeps running while it is open.
	menu->SetAsyncAutoDestruct(true);
	BRect clickRect = ConvertToScreen(Bounds());
	menu->Go(ConvertToScreen(where), true, true, clickRect, true);
}


void
WeatherView::MouseDown(BPoint where)
{
	ShowMenu(where);
}


void
WeatherView::GetPreferredSize(float* width, float* height)
{
	if (width != NULL)
		*width = 46.0f;
	if (height != NULL)
		*height = 15.0f;
}


// ---- glyphs, drawn on a 16x16 grid ----------------------------------------------

void
WeatherView::DrawSun(float x, float y, float radius)
{
	SetPenSize(1.2f);
	SetHighColor(kGlyphColor);
	for (int i = 0; i < 8; i++) {
		double angle = i * M_PI / 4.0;
		float c = (float)cos(angle);
		float s = (float)sin(angle);
		StrokeLine(BPoint(x + c * (radius + 1.5f), y + s * (radius + 1.5f)),
			BPoint(x + c * (radius + 3.0f), y + s * (radius + 3.0f)));
	}
	SetPenSize(1.0f);
	FillEllipse(BPoint(x, y), radius, radius);
}


void
WeatherView::DrawMoon(float x, float y, float radius)
{
	SetHighColor(kGlyphColor);
	FillEllipse(BPoint(x, y), radius, radius);
	// Bite the crescent out with the tray's own background.
	SetHighColor(LowColor());
	FillEllipse(BPoint(x + radius * 0.55f, y - radius * 0.45f),
		radius * 0.85f, radius * 0.85f);
}


// A cloud 14 wide and 8 tall with its top-left corner at (x, y).
void
WeatherView::DrawCloud(float x, float y, rgb_color fill, rgb_color edge)
{
	for (int pass = 0; pass < 2; pass++) {
		float grow = pass == 0 ? 1.0f : 0.0f;
		SetHighColor(pass == 0 ? edge : fill);
		FillEllipse(BPoint(x + 4.0f, y + 5.0f), 3.0f + grow, 3.0f + grow);
		FillEllipse(BPoint(x + 8.0f, y + 3.5f), 3.8f + grow, 3.5f + grow);
		FillEllipse(BPoint(x + 11.0f, y + 5.5f), 2.5f + grow, 2.5f + grow);
		FillRoundRect(BRect(x + 1.0f - grow, y + 4.5f - grow,
			x + 13.5f + grow, y + 8.0f + grow), 2.0f, 2.0f);
	}
}


void
WeatherView::DrawGlyph(BRect box)
{
	float x = box.left;
	float y = box.top;
	int code = fWeather.code;
	bool day = fWeather.isDay;

	// Solid black silhouettes. Clouds get a one pixel ring of the tray
	// background, which keeps them apart from a sun, moon or bolt they overlap.
	rgb_color fill = kGlyphColor;
	rgb_color edge = LowColor();

	SetDrawingMode(B_OP_OVER);
	SetPenSize(1.0f);

	if (!fValid) {
		DrawCloud(x + 1, y + 4, fill, edge);
		return;
	}

	if (code <= 1) {
		if (day)
			DrawSun(x + 8, y + 8, 3.3f);
		else
			DrawMoon(x + 8, y + 8, 5.0f);
	} else if (code == 2) {
		if (day)
			DrawSun(x + 5, y + 5, 2.4f);
		else
			DrawMoon(x + 5.5f, y + 5, 3.8f);
		DrawCloud(x + 2, y + 6, fill, edge);
	} else if (code == 3) {
		DrawCloud(x + 1, y + 4, fill, edge);
	} else if (code == 45 || code == 48) {
		SetPenSize(1.6f);
		SetHighColor(fill);
		StrokeLine(BPoint(x + 2, y + 5), BPoint(x + 13, y + 5));
		StrokeLine(BPoint(x + 4, y + 8), BPoint(x + 15, y + 8));
		StrokeLine(BPoint(x + 1, y + 11), BPoint(x + 12, y + 11));
		SetPenSize(1.0f);
	} else if (code >= 71 && code <= 77 || code == 85 || code == 86) {
		DrawCloud(x + 1, y + 1, fill, edge);
		SetHighColor(fill);
		FillEllipse(BPoint(x + 4.5f, y + 12.5f), 1.2f, 1.2f);
		FillEllipse(BPoint(x + 8.0f, y + 14.5f), 1.2f, 1.2f);
		FillEllipse(BPoint(x + 11.5f, y + 12.5f), 1.2f, 1.2f);
	} else if (code >= 95) {
		DrawCloud(x + 1, y + 1, fill, edge);
		BPoint bolt[] = {
			BPoint(x + 9, y + 8), BPoint(x + 5.5f, y + 12.5f),
			BPoint(x + 8, y + 12.5f), BPoint(x + 6.5f, y + 16),
			BPoint(x + 11.5f, y + 11), BPoint(x + 9, y + 11),
			BPoint(x + 10.5f, y + 8)
		};
		// The background ring cuts the bolt out of the cloud it overlaps.
		SetHighColor(edge);
		StrokePolygon(bolt, 7);
		SetHighColor(fill);
		FillPolygon(bolt, 7);
	} else {
		// Drizzle, rain and showers.
		DrawCloud(x + 1, y + 1, fill, edge);
		SetPenSize(1.3f);
		SetHighColor(fill);
		float drop = code <= 57 ? 1.8f : 3.0f;
		StrokeLine(BPoint(x + 5, y + 11.5f), BPoint(x + 5 - drop / 2,
			y + 11.5f + drop));
		StrokeLine(BPoint(x + 8.5f, y + 11.5f), BPoint(x + 8.5f - drop / 2,
			y + 11.5f + drop));
		StrokeLine(BPoint(x + 12, y + 11.5f), BPoint(x + 12 - drop / 2,
			y + 11.5f + drop));
		SetPenSize(1.0f);
	}
}


// A small warning triangle over the glyph's lower right corner, ringed with
// the tray background like the clouds, while an alert is in force.
void
WeatherView::DrawAlertMark(BRect box)
{
	float x = box.left;
	float y = box.top;
	BPoint triangle[] = {
		BPoint(x + 12.0f, y + 8.0f), BPoint(x + 16.5f, y + 15.5f),
		BPoint(x + 7.5f, y + 15.5f)
	};
	SetDrawingMode(B_OP_OVER);
	SetPenSize(2.0f);
	SetHighColor(LowColor());
	StrokePolygon(triangle, 3);
	SetPenSize(1.0f);
	SetHighColor(kAlertColor);
	FillPolygon(triangle, 3);
	SetHighColor(255, 255, 255);
	StrokeLine(BPoint(x + 12, y + 10.5f), BPoint(x + 12, y + 12.5f));
	StrokeLine(BPoint(x + 12, y + 14), BPoint(x + 12, y + 14));
}


void
WeatherView::Draw(BRect updateRect)
{
	FillRect(updateRect, B_SOLID_LOW);

	BRect bounds = Bounds();
	float top = floor((bounds.Height() - 15.0f) / 2.0f);
	DrawGlyph(BRect(0, top, 15, top + 15));
	if (fAlerts.count > 0)
		DrawAlertMark(BRect(0, top, 15, top + 15));

	BString text;
	if (fValid)
		text << (int32)Round(fWeather.temperature) << DEGREE;
	else
		text = "--";

	SetHighColor(ui_color(B_MENU_ITEM_TEXT_COLOR));
	SetDrawingMode(B_OP_OVER);

	font_height fh;
	GetFontHeight(&fh);
	float y = (bounds.Height() - (fh.ascent + fh.descent)) / 2 + fh.ascent;
	DrawString(text.String(), BPoint(19.0f, y));
}


// ---- the Deskbar add-on entry point ---------------------------------------------

extern "C" _EXPORT BView* instantiate_deskbar_item(float maxWidth,
	float maxHeight);

extern "C" _EXPORT BView*
instantiate_deskbar_item(float maxWidth, float maxHeight)
{
	(void)maxWidth;
	(void)maxHeight;
	return new WeatherView(BRect(0, 0, 45, 15));
}


// ---- the application: add the replicant, then get out of the way ------------

class App : public BApplication {
public:
	App()
		:
		BApplication(APP_SIGNATURE),
		fRemove(false)
	{
	}

	void SetRemove(bool remove) { fRemove = remove; }

	virtual void ReadyToRun()
	{
		BDeskbar deskbar;

		if (deskbar.HasItem(REPLICANT_NAME))
			deskbar.RemoveItem(REPLICANT_NAME);

		if (!fRemove) {
			app_info info;
			if (be_app->GetAppInfo(&info) == B_OK) {
				int32 id;
				if (deskbar.AddItem(&info.ref, &id) != B_OK)
					fprintf(stderr, "could not add the tray item\n");
			}
		}
		Quit();
	}

private:
	bool fRemove;
};


static int
PrintWeather()
{
	Settings settings;
	LoadSettings(&settings);

	Weather weather;
	BString error;
	time_t updated = time(NULL);
	int first = 0;
	int firstHour = 0;
	if (FetchWeather(settings, &weather, &error))
		SaveCache(settings, weather, updated);
	else {
		fprintf(stderr, "%s: %s\n", settings.name, error.String());
		if (!LoadCache(settings, &weather, &updated))
			return 1;
		first = DaysSince(updated);
		firstHour = HoursSince(updated);
	}

	const char* unit = weather.fahrenheit ? DEGREE "F" : DEGREE "C";
	printf("%s (%.4f, %.4f)\n", settings.name, settings.latitude,
		settings.longitude);
	printf("%s, %d%s, feels like %d%s, humidity %d%%, wind %d %s, %s\n",
		ConditionName(weather.code), Round(weather.temperature), unit,
		Round(weather.feelsLike), unit, Round(weather.humidity),
		Round(weather.wind), weather.fahrenheit ? "mph" : "km/h",
		weather.isDay ? "day" : "night");
	for (int i = first; i < weather.days; i++) {
		printf("%s  %s  %d / %d%s\n", i == first ? "Today" : weather.dayName[i],
			ConditionName(weather.dayCode[i]), Round(weather.dayMax[i]),
			Round(weather.dayMin[i]), unit);
	}
	if (firstHour < weather.hours) {
		printf("Next 24 hours (temperature, chance of precipitation):\n");
		for (int i = firstHour; i < weather.hours; i++) {
			printf("  %02d:00 %3d%s %3d%%%s", (int)weather.hourOfDay[i],
				Round(weather.hourTemp[i]), unit, (int)weather.hourPrecip[i],
				(i - firstHour) % 4 == 3 || i + 1 == weather.hours ? "\n" : "");
		}
	}
	if (error.Length() > 0)
		printf("Updated %s, offline\n", AgeText(updated).String());

	Alerts alerts;
	FetchAlerts(settings, &alerts);
	if (alerts.status == kAlertsUnsupported)
		printf("Weather alerts: not available for this place\n");
	else if (alerts.status == kAlertsFailed)
		printf("Weather alerts: could not be checked\n");
	else if (alerts.count == 0)
		printf("No weather alerts (KMA)\n");
	for (int i = 0; i < alerts.count; i++) {
		const Alert& alert = alerts.alert[i];
		printf("Alert: %s, %s; from %s, issued %s\n",
			AlertTitle(alert).String(), alert.area, alert.effective,
			alert.issued);
	}
	printf("Power: %s, refresh every %d min\n",
		OnBatteryPower() ? "battery" : "AC",
		(int)(kRefreshInterval / 60000000LL)
			* (OnBatteryPower() ? kBatteryFactor : 1));
	return 0;
}


int
main(int argc, char** argv)
{
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--print") == 0)
			return PrintWeather();
	}

	App app;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--remove") == 0)
			app.SetRemove(true);
	}
	app.Run();
	return 0;
}
