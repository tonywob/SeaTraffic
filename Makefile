# Modified 22 December 2026 by Tony Wroblewski: updated the list of files.

include version.mak

TARGET=$(PROJECT)_$(VER).zip

INSTALLDIR=~/X-Plane\ 12/Resources/plugins

FILES=$(PROJECT)-ReadMe.html LICENSE.md $(PROJECT)/lin_x64/$(PROJECT).xpl $(PROJECT)/mac_x64/$(PROJECT).xpl $(PROJECT)/win_x64/$(PROJECT).xpl $(PROJECT)/buildroutes.py $(PROJECT)/routes.txt $(PROJECT)/enhancedby_opensceneryx_logo.png $(PROJECT)/Osm_linkage.png $(PROJECT)/Tanker.dds $(PROJECT)/Tanker_LIT.dds $(PROJECT)/Aframax_tanker_Black.obj $(PROJECT)/Aframax_tanker_Blue.obj $(PROJECT)/Aframax_tanker_Grey.obj $(PROJECT)/Aframax_tanker_Sky.obj $(PROJECT)/Damen_2006_Green.obj $(PROJECT)/Damen_2006_Sky.obj $(PROJECT)/Damen_2006_Red.obj $(PROJECT)/Damen_2006_White.obj $(PROJECT)/Damen_2010.dds $(PROJECT)/Damen_2010_LIT.dds $(PROJECT)/Damen_2010.obj $(PROJECT)/Damen_4212.dds $(PROJECT)/Damen_4212_LIT.dds $(PROJECT)/Damen_4212_Blue.obj $(PROJECT)/Damen_4212_Green.obj $(PROJECT)/Damen_4212_Orange.obj $(PROJECT)/Damen_4212_Sky.obj $(PROJECT)/River_crossing.dds $(PROJECT)/River_crossing_LIT.dds $(PROJECT)/River_crossing.obj $(PROJECT)/wake_foam.dds $(PROJECT)/wake_huge.obj $(PROJECT)/wake_big.obj $(PROJECT)/wake_med.obj $(PROJECT)/wake_sml.obj

all:	$(TARGET)

clean:
	rm $(TARGET)

install:	$(TARGET)
	rm -rf $(INSTALLDIR)/$(PROJECT)
	unzip -o -d $(INSTALLDIR) $(TARGET)

$(TARGET):	$(FILES)
	chmod +x $(PROJECT)/*/*.xpl
	rm -f $(TARGET)
	zip -MM $(TARGET) $+
