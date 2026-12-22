#include "gamebinds.h"

#include <cstdlib>

namespace rc
{
	// Value of attribute aName inside one tag, or "" if absent. The leading space keeps "button" from matching "button2".
	static std::string Attr(const std::string& aTag, const char* aName)
	{
		std::string needle = std::string(" ") + aName + "=\"";
		size_t start = aTag.find(needle);
		if (start == std::string::npos) { return ""; }
		start += needle.size();
		size_t end = aTag.find('"', start);
		if (end == std::string::npos) { return ""; }
		return aTag.substr(start, end - start);
	}

	static GameKey ReadKey(const std::string& aTag, const char* aDevice, const char* aButton, const char* aMod)
	{
		GameKey key;
		std::string device = Attr(aTag, aDevice);
		std::string button = Attr(aTag, aButton);
		if (button.empty()) { return key; }

		if (device == "Keyboard")   { key.Device = GameKey::Keyboard; }
		else if (device == "Mouse") { key.Device = GameKey::Mouse; }
		else                        { return key; }

		key.Button = atoi(button.c_str());
		key.Mod    = atoi(Attr(aTag, aMod).c_str());
		return key;
	}

	std::map<int, GameKey> ParseGameBinds(const std::string& aXml)
	{
		std::map<int, GameKey> binds;
		size_t pos = 0;
		while ((pos = aXml.find("<action", pos)) != std::string::npos)
		{
			size_t end = aXml.find('>', pos);
			if (end == std::string::npos) { break; }
			std::string tag = aXml.substr(pos, end - pos);
			pos = end;

			std::string id = Attr(tag, "id");
			if (id.empty()) { continue; }

			GameKey key = ReadKey(tag, "device", "button", "mod");
			if (key.Device == GameKey::None) { key = ReadKey(tag, "device2", "button2", "mod2"); }
			if (key.Device != GameKey::None) { binds[atoi(id.c_str())] = key; }
		}
		return binds;
	}
}
