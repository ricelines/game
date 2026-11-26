extends RefCounted
## Selected-object presentation; maker, elaboration and measured facts stay separate.


static func elaborated(inspection: Dictionary) -> String:
	var text = ""
	var elaborated = inspection.get("elaborated", [])
	if not elaborated.is_empty():
		text += "\n\nELABORATED DETAILS\n"
		for detail in elaborated:
			text += (
				"%s\n%s · at %.1f s · detail #%s\n"
				% [
					str(detail.get("text", "")),
					str(detail.get("author", "")),
					float(detail.get("created_s", 0)),
					str(detail.get("id", 0))
				]
			)
	return text


static func world_record(inspection: Dictionary, debug: bool) -> String:
	var text = ""
	text += "\nWORLD RECORD\n"
	text += (
		"Model  %s\nMade by  %s · at %.1f s\n"
		% [
			str(inspection.get("model", "—")),
			str(inspection.get("maker", "—")),
			float(inspection.get("created_s", 0))
		]
	)
	var material = inspection.get("measured", {}).get("material", {})
	if material is Dictionary and material.has("name"):
		text += "Material  " + str(material.name) + "\n"
	var allowed: Array[String] = []
	for right in inspection.get("rights", {}):
		if inspection.rights[right].get("allowed", false):
			allowed.append(str(right))
	if inspection.has("rights"):
		text += (
			"Your rights  " + (", ".join(allowed) if not allowed.is_empty() else "observe") + "\n"
		)
	if debug:
		text += "\nDEBUG INSPECTION\n" + JSON.stringify(inspection, "  ")
	return text


static func plot_record(plot: Dictionary) -> String:
	var b = plot.get("bounds", [0, 0, 0, 0])
	var text = "%s · %s\n\n" % [str(plot.get("kind", "lot")), str(plot.get("owner", "—"))]
	text += (
		"Bounds  %.0f, %.0f to %.0f, %.0f m\nSize  %.0f × %.0f m (%.0f m²)\n"
		% [b[0], b[1], b[2], b[3], b[2] - b[0], b[3] - b[1], float(plot.get("area_m2", 0))]
	)
	text += ("Fronts  %s · port %d\n" % [str(plot.get("fronts", "none")), int(plot.get("port", 0))])
	if plot.has("for_sale"):
		text += "For sale  %d (%s)\n" % [int(plot.for_sale.price), str(plot.for_sale.offer)]
	else:
		text += "Not for sale\n"
	text += "Anyone may enter  %s\n" % ("yes" if plot.get("open", false) else "no")
	text += "Anyone may build  %s\n" % ("yes" if plot.get("build_open", false) else "no")
	var rights = plot.get("rights", [])
	if not rights.is_empty():
		text += "\nOTHER RIGHTS ON THIS LAND\n"
		for right in rights:
			text += (
				"%s  %s\n"
				% [JSON.stringify(right.get("holder", {})), ", ".join(right.get("verbs", []))]
			)
	return text
