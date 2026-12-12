/*
 * gEDA - GNU Electronic Design Automation
 * This file is a part of Gerbv.
 *
 *   Copyright (C) 2014 Sergey Alyoshin
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111 USA
 */

/** \file export-dxf.cpp
    \brief Functions for exporting Gerbv images to DXF files
    \ingroup libgerbv
*/

#include "gerbv.h"
#include "gerb_image.h"

#include <iostream>
#include <vector>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>

#include <dl_dxf.h>

#include "common.h"

/* dxflib version difference */			
#ifndef DL_STRGRP_END
# define DL_STRGRP_END STRGRP_END
#endif
#ifndef DL_ATTFLAGS_CODE
# define DL_ATTFLAGS_CODE ATTFLAGS_CODE
#endif
#ifndef DL_TXTHI_CODE
# define DL_TXTHI_CODE TXTHI_CODE
#endif
#ifndef DL_TXT_STYLE_CODE
# define DL_TXT_STYLE_CODE TXT_STYLE_CODE
#endif
#ifndef DL_FIRST_XCOORD_CODE
# define DL_FIRST_XCOORD_CODE FIRST_XCOORD_CODE
#endif
#ifndef DL_FIRST_YCOORD_CODE
# define DL_FIRST_YCOORD_CODE FIRST_YCOORD_CODE
#endif
#ifndef DL_CLOSED_PLINE
# define DL_CLOSED_PLINE CLOSED_PLINE
#endif

enum insunits {
	INSUNITS_NONE = 0,
	INSUNITS_INCH,
	INSUNITS_FEET,
	INSUNITS_MILE,
	INSUNITS_MM,
	INSUNITS_CM,
	INSUNITS_M,
	INSUNITS_KM,
	INSUNITS_MICROINCH,
	INSUNITS_MIL,
	/* ... and more ... */
};

/* Draw a rectangle or capsule in local coordinates, then rotate about
 * the flash center. A bulge of -1 gives the two semicircular end caps. */
static void
write_pad (DL_Dxf &dxf, DL_WriterA &dw, const DL_Attributes &attr,
		double cx, double cy, double w, double h, double angle, bool oval)
{
	if (oval && w == h) {
		dxf.writeCircle(dw, DL_CircleData(cx, cy, 0, w / 2), attr);
		return;
	}
	if (oval && w < h) {
		std::swap(w, h);
		angle += M_PI_2;
	}
	double x = (oval ? w - h : w) / 2, y = h / 2;
	dxf.writePolyline(dw, DL_PolylineData(4, 0, 0, DL_CLOSED_PLINE), attr);
	for (int i = 0; i < 4; ++i) {
		double dx = (i < 2) ? -x : x;
		double dy = (i == 0 || i == 3) ? -y : y;
		gerbv_rotate_coord(&dx, &dy, angle);
		dxf.writeVertex(dw, DL_VertexData(cx + dx, cy + dy, 0,
				oval && i % 2 == 0 ? -1 : 0));
	}
	dxf.writePolylineEnd(dw);
}

/* Recognize the centered primitives produced by rotate_flash_as_macro.
 * Join the two caps to their connecting rectangle as one closed outline. */
static bool
write_rotated_pad (DL_Dxf &dxf, DL_WriterA &dw, const DL_Attributes &attr,
		double x, double y, const gerbv_simplified_amacro_t *part)
{
	if (!part)
		return false;
	const gerbv_simplified_amacro_t *caps = nullptr;
	if (part->type == GERBV_APTYPE_MACRO_CIRCLE && part->next &&
			part->next->type == GERBV_APTYPE_MACRO_CIRCLE &&
			part->next->parameter[CIRCLE_EXPOSURE] == 1) {
		caps = part;
		part = part->next->next;
		if (!part || part->type != GERBV_APTYPE_MACRO_LINE21)
			return false;
	}
	/* Validate the body and optional centered hole before writing either. */
	for (auto p = part; p; p = p->next) {
		int exposure = p == part ? 1 : 0;
		if (!exposure && p->next)
			return false;
		if (p->type == GERBV_APTYPE_MACRO_LINE21) {
			if (p->parameter[LINE21_EXPOSURE] != exposure ||
					p->parameter[LINE21_CENTER_X] || p->parameter[LINE21_CENTER_Y])
				return false;
		} else if (p->type == GERBV_APTYPE_MACRO_CIRCLE) {
			if (p->parameter[CIRCLE_EXPOSURE] != exposure ||
					p->parameter[CIRCLE_CENTER_X] || p->parameter[CIRCLE_CENTER_Y])
				return false;
		} else {
			return false;
		}
	}
	for (auto p = part; p; p = p->next) {
		const double *v = p->parameter;
		if (p->type == GERBV_APTYPE_MACRO_CIRCLE) {
			dxf.writeCircle(dw, DL_CircleData(x, y, 0, v[CIRCLE_DIAMETER] / 2), attr);
			continue;
		}
		double w = v[LINE21_WIDTH], h = v[LINE21_HEIGHT];
		double angle = DEG2RAD(v[LINE21_ROTATION]);
		if (caps) {
			double d = caps->parameter[CIRCLE_DIAMETER];
			double dx = -caps->parameter[CIRCLE_CENTER_X];
			double dy = -caps->parameter[CIRCLE_CENTER_Y];
			if (caps->parameter[CIRCLE_EXPOSURE] != 1 ||
					fabs(d - caps->next->parameter[CIRCLE_DIAMETER]) > GERBV_PRECISION_LINEAR_INCH ||
					fabs(dx - caps->next->parameter[CIRCLE_CENTER_X]) > GERBV_PRECISION_LINEAR_INCH ||
					fabs(dy - caps->next->parameter[CIRCLE_CENTER_Y]) > GERBV_PRECISION_LINEAR_INCH ||
					fabs(caps->parameter[CIRCLE_ROTATION] - caps->next->parameter[CIRCLE_ROTATION]) > 1e-4)
				return false;
			gerbv_rotate_coord(&dx, &dy, DEG2RAD(caps->parameter[CIRCLE_ROTATION]) - angle);
			if (fabs(h - d) < GERBV_PRECISION_LINEAR_INCH &&
					hypot(dx - w / 2, dy) < GERBV_PRECISION_LINEAR_INCH)
				w += d;
			else if (fabs(w - d) < GERBV_PRECISION_LINEAR_INCH &&
					hypot(dx, dy - h / 2) < GERBV_PRECISION_LINEAR_INCH)
				h += d;
			else
				return false;
		}
		write_pad(dxf, dw, attr, x, y, w, h, angle, caps != nullptr);
		caps = nullptr;
	}
	return true;
}

extern "C"
{
gboolean
gerbv_export_dxf_file_from_image(const gchar *file_name,
		gerbv_image_t *input_img,
		gerbv_user_transformation_t *trans)
{
	DL_Codes::version exportVersion = DL_Codes::AC1015;
	DL_Dxf* dxf;
	DL_WriterA* dw;
	gerbv_aperture_t *apert;
	gerbv_image_t *img;
	gerbv_net_t *net;
	double x[4], y[4], dx, dy, nom;

	/* Duplicate the image, cleaning it in the process */
	img = gerbv_image_duplicate_image(input_img, trans);
	if (!img)
		return FALSE;

	dxf = new DL_Dxf();
	dw = dxf->out(file_name, exportVersion);

	if (dw == NULL) {
		GERB_MESSAGE(_("Can't open file for writing: %s"), file_name);
		gerbv_destroy_image (img);
		delete dxf;
		return FALSE;
	}

	/* Output decimals as dots for all locales */
	setlocale(LC_NUMERIC, "C");

	dxf->writeHeader(*dw);

	dw->dxfString(DL_STRGRP_END, "$INSUNITS");
	dw->dxfInt(DL_ATTFLAGS_CODE, INSUNITS_INCH);

	dw->dxfString(DL_STRGRP_END, "$DIMEXE");
	dw->dxfReal(DL_TXTHI_CODE, 1.25);

	dw->dxfString(DL_STRGRP_END, "$TEXTSTYLE");
	dw->dxfString(DL_TXT_STYLE_CODE, "Standard");

	/* TODO ? */
	dw->dxfString(DL_STRGRP_END, "$LIMMIN");
	dw->dxfReal(DL_FIRST_XCOORD_CODE, 0.0);
	dw->dxfReal(DL_FIRST_YCOORD_CODE, 0.0);

	dw->sectionEnd();

	dw->sectionTables();
	dxf->writeVPort(*dw);

	/* Line types */
#if (DL_VERSION_MAJOR == 3)
	dw->tableLinetypes(1);
	dxf->writeLinetype(*dw, DL_LinetypeData("ByLayer", "ByLayer", 0, 0, 0));
#else
	dw->tableLineTypes(1);
	dxf->writeLineType(*dw, DL_LineTypeData("ByLayer", 0));
#endif

	dw->tableEnd();

	/* Layers */
	dw->tableLayers(1);			/* One layer */

#if (DL_VERSION_MAJOR == 3)
	dxf->writeLayer(*dw, DL_LayerData("0", 0),
			DL_Attributes("",
				DL_Codes::black,/* Color */
				10,		/* Width */
				"Continuous", 1)); /* Line style and scale */
#else
	dxf->writeLayer(*dw, DL_LayerData("0", 0),
			DL_Attributes("",
				DL_Codes::black,/* Color */
				10,		/* Width */
				"Continuous"));	/* Line style */
#endif

	dw->tableEnd();

#if (DL_VERSION_MAJOR == 3)
	dxf->writeStyle(*dw, DL_StyleData("Standard",
				0, 2.5, 1.0, 0.0, 0, 2.5, "txt", ""));
#else
	dxf->writeStyle(*dw);
#endif

	dxf->writeView(*dw);
	dxf->writeUcs(*dw);
	dw->tableAppid(1);
	dw->tableAppidEntry(0x12);
	dw->dxfString(2, "ACAD");
	dw->dxfInt(DL_ATTFLAGS_CODE, 0);
	dw->tableEnd();
	dw->sectionEnd();

	/* All entities */
	dw->sectionEntities();

#if (DL_VERSION_MAJOR == 3)
	DL_Attributes *attr = new DL_Attributes("0", 0, -1, "ByLayer", 1.0);
#else
	DL_Attributes *attr = new DL_Attributes("0", 0, -1, "ByLayer");
#endif

	for (net = img->netlist; net != NULL; net = net->next) {
		if (net->interpolation == GERBV_INTERPOLATION_PAREA_START) {
			/* DXF group 90 must agree with the emitted vertex count,
			 * including all segments used to approximate arcs. */
			std::vector<DL_VertexData> vertices;
			net = net->next;

			while (net != NULL && net->interpolation !=
					GERBV_INTERPOLATION_PAREA_END) {
				if (net->aperture_state ==
						GERBV_APERTURE_STATE_ON) {
					if ((net->interpolation == GERBV_INTERPOLATION_CW_CIRCULAR ||
					     net->interpolation == GERBV_INTERPOLATION_CCW_CIRCULAR) &&
					    net->cirseg) {
						double a1 = DEG2RAD(net->cirseg->angle1);
						double a2 = DEG2RAD(net->cirseg->angle2);
						double ar = net->cirseg->width / 2.0;
						double cx = net->cirseg->cp_x;
						double cy = net->cirseg->cp_y;
						int steps = (int)(fabs(net->cirseg->angle2 -
								net->cirseg->angle1) / 2.0) + 1;
						for (int s = 1; s <= steps; s++) {
							double a = a1 + (a2 - a1) * s / steps;
							vertices.push_back(
								DL_VertexData(
									cx + ar * cos(a),
									cy + ar * sin(a),
									0, 0));
						}
					} else {
						vertices.push_back(
							DL_VertexData(
								COORD2INS(net->stop_x),
								COORD2INS(net->stop_y),
								0, 0));
					}
				}
				net = net->next;
			}

			if (!vertices.empty()) {
				dxf->writePolyline(*dw,
					DL_PolylineData(vertices.size(), 0, 0, DL_CLOSED_PLINE), *attr);
				for (const auto &vertex : vertices)
					dxf->writeVertex(*dw, vertex);
				dxf->writePolylineEnd(*dw);
			}
			if (!net)
				break;
			continue;
		}

		if (net->interpolation == GERBV_INTERPOLATION_DELETED)
			continue;
		apert = img->aperture[net->aperture];
		if (!apert)
			continue;

		switch (net->aperture_state) {
		case GERBV_APERTURE_STATE_FLASH: {
			double cx = net->stop_x, cy = net->stop_y;
			const double *v = apert->parameter;
			const double *hole = nullptr;
			double angle = 0;
			switch (apert->type) {
			case GERBV_APTYPE_CIRCLE:
				dxf->writeCircle(*dw, DL_CircleData(cx, cy, 0, v[0] / 2), *attr);
				hole = v + 1;
				break;
			case GERBV_APTYPE_RECTANGLE:
			case GERBV_APTYPE_OVAL:
				write_pad(*dxf, *dw, *attr, cx, cy, v[0], v[1], 0,
						apert->type == GERBV_APTYPE_OVAL);
				hole = v + 2;
				break;
			case GERBV_APTYPE_POLYGON:
				if (v[1] < 3 || v[1] > 12)
					break;
				angle = DEG2RAD(v[2]);
				dxf->writePolyline(*dw, DL_PolylineData((int)v[1], 0, 0, DL_CLOSED_PLINE), *attr);
				for (int i = 0; i < (int)v[1]; ++i) {
					double a = angle + 2 * M_PI * i / v[1];
					dxf->writeVertex(*dw, DL_VertexData(cx + v[0] / 2 * cos(a),
								cy + v[0] / 2 * sin(a), 0, 0));
				}
				dxf->writePolylineEnd(*dw);
				hole = v + 3;
				break;
			case GERBV_APTYPE_MACRO:
				if (write_rotated_pad(*dxf, *dw, *attr, cx, cy, apert->simplified))
					break;
				[[fallthrough]];
			default:
/* TODO: other GERBV_APTYPE_ */
				GERB_COMPILE_WARNING(
						"%s:%d: aperture type %d is "
						"not yet supported",
						__func__, __LINE__,
						apert->type);
				break;
			}
			if (hole && hole[0] > 0) {
				if (hole[1] > 0)
					write_pad(*dxf, *dw, *attr, cx, cy, hole[0], hole[1], angle, false);
				else
					dxf->writeCircle(*dw, DL_CircleData(cx, cy, 0, hole[0] / 2), *attr);
			}
			break;
		}
		case GERBV_APERTURE_STATE_ON:
			if ((net->interpolation == GERBV_INTERPOLATION_CW_CIRCULAR ||
			     net->interpolation == GERBV_INTERPOLATION_CCW_CIRCULAR) &&
			    net->cirseg) {
				double a1 = net->cirseg->angle1;
				double a2 = net->cirseg->angle2;
				if (net->interpolation == GERBV_INTERPOLATION_CW_CIRCULAR) {
					double tmp = a1;
					a1 = a2;
					a2 = tmp;
				}
				dxf->writeArc(*dw,
					DL_ArcData(net->cirseg->cp_x,
						   net->cirseg->cp_y, 0.0,
						   net->cirseg->width / 2.0,
						   a1, a2),
					*attr);
				break;
			}
			/* Line or cut slot in drill file */
			switch (apert->type) {
			case GERBV_APTYPE_RECTANGLE: {
				double pts[6][2];
				int n = gerbv_rect_draw_vertices(net, apert, pts);
				if (!n)
					break;
				dxf->writePolyline(*dw, DL_PolylineData(n, 0, 0, DL_CLOSED_PLINE), *attr);
				for (int i = 0; i < n; ++i)
					dxf->writeVertex(*dw, DL_VertexData(pts[i][0], pts[i][1], 0, 0));
				dxf->writePolylineEnd(*dw);
				break;
			}
			case GERBV_APTYPE_CIRCLE:
				/* Calculate perpendicular vector */
				dx = net->stop_x - net->start_x;
				dy = net->stop_y - net->start_y;
				if (dx == 0 && dy == 0) {
					dxf->writeCircle(*dw, DL_CircleData(net->stop_x, net->stop_y, 0,
								apert->parameter[0] / 2), *attr);
					break;
				}
				nom = apert->parameter[0] /
					(2*sqrt(dx*dx + dy*dy));
				dx = dx * nom;
				dy = dy * nom;

				/* Line 1 of 2 */
				x[0] = net->stop_x + dy;
				y[0] = net->stop_y - dx;
				x[1] = net->start_x + dy;
				y[1] = net->start_y - dx;

				/* Line 2 of 2 */
				x[2] = net->start_x - dy;
				y[2] = net->start_y + dx;
				x[3] = net->stop_x - dy;
				y[3] = net->stop_y + dx;

				dxf->writePolyline(*dw,
					DL_PolylineData(4, 0, 0, DL_CLOSED_PLINE),
					*attr);
				dxf->writeVertex(*dw,
					DL_VertexData(x[3], y[3], 0, -1));
				dxf->writeVertex(*dw,
					DL_VertexData(x[0], y[0], 0, 0));
				dxf->writeVertex(*dw,
					DL_VertexData(x[1], y[1], 0, -1));
				dxf->writeVertex(*dw,
					DL_VertexData(x[2], y[2], 0, 0));

				dxf->writePolylineEnd(*dw);
				break;
			default:
				GERB_COMPILE_WARNING(
						"%s:%d: aperture type %d is "
						"not yet supported",
						__func__, __LINE__,
						apert->type);
				break;
			}
			break;
		default:
			break;
		}

	}

	gerbv_destroy_image(img);

	dw->sectionEnd();

	dxf->writeObjects(*dw);
	dxf->writeObjectsEnd(*dw);
	dw->dxfEOF();
	dw->close();

	delete attr;
	delete dw;
	delete dxf;

	setlocale(LC_NUMERIC, "");	/* Return to the default locale */

	return TRUE;
}
} /* extern "C" */
